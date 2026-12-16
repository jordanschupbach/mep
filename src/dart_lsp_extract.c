// Build matching and enclosing bracket indices before walking declarations.
#include "dart_lsp_internal.h"
typedef enum { CTX_TOP, CTX_CLASS, CTX_ENUM, CTX_EXTENSION } Ctx;
typedef struct {
    Arena *arena;
    StrView text;
    Tokens toks;
    Indices match;
    FileDecls *fd;
    bool document;
    Locals locals;
} Extractor;
static void brackets(Arena *a, Tokens tokens, Indices *match, Indices *encl) {
    Indices stack = {0};
    for (size_t i = 0; i < tokens.len; i++) {
        Token t = tokens.items[i];
        arena_push(a, match, -1);
        arena_push(a, encl, stack.len ? stack.items[stack.len - 1] : -1);
        if (t.kind != TK_PUNCT || t.text.len != 1) continue;
        char c = t.text.ptr[0];
        if (c == '(' || c == '[' || c == '{')
            arena_push(a, &stack, (int)i);
        else if (c == ')' || c == ']' || c == '}') {
            char want = c == ')' ? '(' : c == ']' ? '[' : '{';
            for (size_t j = stack.len; j-- > 0;) {
                int open = stack.items[j];
                if (tokens.items[open].text.ptr[0] != want) continue;
                match->items[open] = (int)i;
                match->items[i] = open;
                stack.len = j;
                break;
            }
            encl->items[i] = stack.len ? stack.items[stack.len - 1] : -1;
        }
    }
}
static bool modifier(StrView name) {
    static const char *const mods[] = {
        "abstract", "base",      "interface", "sealed", "static", "external", "late",
        "const",    "covariant", "augment",   "macro",  "inline", "final",    "factory",
    };
    for (size_t i = 0; i < sizeof(mods) / sizeof(*mods); i++)
        if (sv_eq_cstr(name, mods[i])) return true;
    return false;
}
static int count(Extractor *x) {
    return (int)x->toks.len;
}
static Token token(Extractor *x, int i) {
    return i >= 0 && i < count(x) ? x->toks.items[i] : (Token){.kind = TK_PUNCT, .text = SV_LIT("")};
}
static int match(Extractor *x, int i) {
    return i >= 0 && i < count(x) ? x->match.items[i] : -1;
}
static void run(Extractor *x);
static int sig(Extractor *x, int i);
static int next(Extractor *x, int i);
static StrView src(Extractor *x, int a, int b_excl);
static StrView src_no_comments(Extractor *x, int a, int b_excl);
static int skip_angles(Extractor *x, int i, int limit);
static int skip_expr(Extractor *x, int i, int limit, bool comma);
static int find_name_tok(Extractor *x, const Decl d, StrView name);
static StrView field_type(Extractor *x, StrView cls, StrView name);
static Decl make(Extractor *x, DeclKind kind, int name_tok, StrView container, StrView doc, int depth);
static Params parse_params(Extractor *x, int open, int close);
static void split(Extractor *x, int a, int b, bool named, bool optional, Params *out);
static Param one_param(Extractor *x, int a, int b);
static StrView guess_type(Extractor *x, int a, int b);
static void members(Extractor *x, int b, int e, StrView container, Ctx ctx, int depth);
static int declaration(Extractor *x, int i, int e, StrView container, Ctx ctx, StrView doc, int depth);
static void set_signature(Extractor *x, Decl *d, int start, int end_excl);
static IndexedStrings supers(Extractor *x, int a, int b);
static int class_like(Extractor *x, int start, int kw, int e, DeclKind kind, StrView container, StrView doc, int depth);
static int parse_enum(Extractor *x, int start, int kw, int e, StrView container, StrView doc, int depth);
static int extension(Extractor *x, int start, int kw, int e, StrView container, StrView doc, int depth);
static int ext_type(Extractor *x, int start, int type_kw, int e, StrView container, StrView doc, int depth);
static int parse_typedef(Extractor *x, int start, int kw, int e, StrView container, StrView doc, int depth);
static int body(Extractor *x, int k, int e, Decl *d);
static int member(Extractor *x, int start, int i, int e, StrView container, Ctx ctx, StrView doc, int depth,
                  bool is_static, bool is_factory, bool is_const);
static StrView type_text(Extractor *x, int a, int b);
static int type_end(Extractor *x, int k, int limit);
static void add_local(Extractor *x, int name_tok, StrView type, int scope_e, int init_s, int init_e, bool element);
static int var_decl(Extractor *x, int k, int limit, int scope_e, StrView declared_type);
static bool statement_start(Extractor *x, int k, int a);
static void parse_locals(Extractor *x, int a, int b);
static void closure_params(Extractor *x, int open, int b);
static void run(Extractor *x) {
    members(x, 0, count(x), SV_LIT(""), CTX_TOP, 0);
    if (x->document) {
        for (size_t i = 0; i < x->fd->decls.len; i++) {
            const Decl d = x->fd->decls.items[i];
            if (d.body_open < 0) continue;
            {
                Params list = d.params;
                for (size_t index = 0; index < list.len; index++) {
                    Param p = list.items[index];
                    if ((!p.name.len)) continue;
                    Local l = {.init_s = -1, .init_e = -1};
                    l.name = p.name;
                    l.type = p.type;
                    l.param = true;
                    l.decl_tok = find_name_tok(x, d, p.name);
                    l.scope_s = d.body_open;
                    l.scope_e = d.body_close;
                    if ((!l.type.len) && d.kind == DK_CONSTRUCTOR) l.type = field_type(x, d.container, p.name);
                    arena_push(x->arena, &x->locals, l);
                }
            }
            parse_locals(x, d.body_open, d.body_close);
        }
    }
}

static int sig(Extractor *x, int i) {
    while (i < count(x) && is_comment(token(x, i)))
        i++;
    return i;
}

static int next(Extractor *x, int i) {
    return sig(x, i + 1);
}

static StrView src(Extractor *x, int a, int b_excl) {
    if (a >= b_excl || a < 0 || b_excl > count(x)) return SV_LIT("");
    const size_t s = token(x, a).off, e = token(x, b_excl - 1).end_off;
    return indexed_collapse(x->arena, sv_sub(x->text, s, e - s));
}

static StrView src_no_comments(Extractor *x, int a, int b_excl) {
    Str out = {0};
    int k = a;
    while (k < b_excl) {
        if (is_comment(token(x, k))) {
            k++;
            continue;
        }
        int e = k;
        while (e < b_excl && !is_comment(token(x, e)))
            e++;
        if (out.len) str_push(&out, ' ');
        str_append(&out, src(x, k, e));
        k = e;
    }
    return indexed_take(x->arena, &out);
}

static int skip_angles(Extractor *x, int i, int limit) {
    int depth = 0;
    for (int k = i; k < limit; k++) {
        Token t = token(x, k);
        if (t.kind != TK_PUNCT) continue;
        if (sv_eq_cstr(t.text, "<"))
            depth++;
        else if (sv_eq_cstr(t.text, ">"))
            depth--;
        else if (sv_eq_cstr(t.text, ">>"))
            depth -= 2;
        else if (sv_eq_cstr(t.text, ">>>"))
            depth -= 3;
        else if (sv_eq_cstr(t.text, "(") || sv_eq_cstr(t.text, "[")) {
            if (match(x, k) > k) k = match(x, k);
            continue;
        } else if (sv_eq_cstr(t.text, "{") || sv_eq_cstr(t.text, ";") || sv_eq_cstr(t.text, "=") ||
                   sv_eq_cstr(t.text, "=>")) {
            return k;
        }
        if (depth <= 0) return k + 1;
    }
    return limit;
}

static int skip_expr(Extractor *x, int i, int limit, bool comma) {
    for (int k = i; k < limit; k++) {
        Token t = token(x, k);
        if (t.kind != TK_PUNCT) continue;
        if (sv_eq_cstr(t.text, "(") || sv_eq_cstr(t.text, "[") || sv_eq_cstr(t.text, "{")) {
            if (match(x, k) > k) {
                k = match(x, k);
                continue;
            }
            return k;
        }
        if (sv_eq_cstr(t.text, ")") || sv_eq_cstr(t.text, "]") || sv_eq_cstr(t.text, "}")) return k;
        if (sv_eq_cstr(t.text, ";") || (comma && sv_eq_cstr(t.text, ","))) return k;
    }
    return limit;
}

static int find_name_tok(Extractor *x, const Decl d, StrView name) {
    int from = 0;
    for (int k = 0; k < count(x); k++) {
        if (token(x, k).line == d.line) {
            from = k;
            break;
        }
    }
    for (int k = from; k < count(x) && k < d.body_open; k++) {
        if (token(x, k).kind == TK_IDENT && sv_eq(token(x, k).text, name)) return k;
    }
    return d.body_open;
}

static StrView field_type(Extractor *x, StrView cls, StrView name) {
    {
        Decls list = x->fd->decls;
        for (size_t index = 0; index < list.len; index++) {
            Decl d = list.items[index];
            if (sv_eq(d.container, cls) && sv_eq(d.name, name) && (d.kind == DK_FIELD || d.kind == DK_GETTER))
                return d.type;
        }
    }
    return SV_LIT("");
}

static Decl make(Extractor *x, DeclKind kind, int name_tok, StrView container, StrView doc, int depth) {
    Decl d = {.body_open = -1, .body_close = -1, .body_end_line = -1};
    d.kind = kind;
    d.container = container;
    d.doc = doc;
    d.depth = depth;
    if (name_tok >= 0 && name_tok < count(x)) {
        Token t = token(x, name_tok);
        d.name = t.text;
        d.line = t.line;
        d.col = t.col;
        d.end_col = t.col + (int)(t.text.len);
    }
    return d;
}

static Params parse_params(Extractor *x, int open, int close) {
    Params out = {0};
    if (open < 0 || close <= open) return out;
    split(x, open + 1, close, false, false, &out);
    return out;
}

static void split(Extractor *x, int a, int b, bool named, bool optional, Params *out) {
    int k = a;
    while (k < b) {
        k = sig(x, k);
        if (k >= b) break;
        if ((is_p(token(x, k), "[") || is_p(token(x, k), "{")) && match(x, k) > k && match(x, k) <= b) {
            split(x, k + 1, match(x, k), is_p(token(x, k), "{"), true, out);
            k = match(x, k) + 1;
            continue;
        }
        int e = k;
        while (e < b && !is_p(token(x, e), ",")) {
            if ((is_p(token(x, e), "(") || is_p(token(x, e), "[") || is_p(token(x, e), "{")) && match(x, e) > e &&
                match(x, e) < b) {
                if (e > k && (is_p(token(x, e), "[") || is_p(token(x, e), "{")) && !is_p(token(x, e - 1), "=") &&
                    !is_p(token(x, e - 1), ":")) {
                    // `int a, [int b]`: the group starts a new segment.
                    break;
                }
                e = match(x, e);
            }
            e++;
        }
        if (e > k) {
            Param p = one_param(x, k, e);
            p.named = named;
            p.optional = optional && !p.required;
            if (p.name.len || p.text.len) arena_push(x->arena, out, p);
        }
        k = e < b && is_p(token(x, e), ",") ? e + 1 : e;
    }
}

static Param one_param(Extractor *x, int a, int b) {
    Param p = {0};
    int k = sig(x, a);
    // Annotations.
    while (k < b && is_p(token(x, k), "@")) {
        k = next(x, k);
        while (k < b && (token(x, k).kind == TK_IDENT || is_p(token(x, k), ".")))
            k = next(x, k);
        if (k < b && is_p(token(x, k), "(") && match(x, k) > k) k = next(x, match(x, k));
    }
    const int text_s = k;
    int stop = b;
    for (int j = k; j < b; j++) {
        if ((is_p(token(x, j), "(") || is_p(token(x, j), "[") || is_p(token(x, j), "{") || is_p(token(x, j), "<")) &&
            j > k) {
            if (is_p(token(x, j), "<")) {
                j = skip_angles(x, j, b) - 1;
            } else if (match(x, j) > j) {
                j = match(x, j);
            }
            continue;
        }
        if (is_p(token(x, j), "=") || is_p(token(x, j), ":")) {
            stop = j;
            break;
        }
    }
    p.text = src_no_comments(x, text_s, b);
    // Modifiers.
    while (k < stop && token(x, k).kind == TK_IDENT &&
           (sv_eq_cstr(token(x, k).text, "required") || sv_eq_cstr(token(x, k).text, "covariant") ||
            sv_eq_cstr(token(x, k).text, "final") || sv_eq_cstr(token(x, k).text, "const") ||
            sv_eq_cstr(token(x, k).text, "var"))) {
        if (sv_eq_cstr(token(x, k).text, "required")) p.required = true;
        k = next(x, k);
    }
    // The name: the last identifier at depth 0 before the default.
    int name_tok = -1;
    for (int j = k; j < stop; j++) {
        if (is_p(token(x, j), "(") && match(x, j) > j && match(x, j) < stop) {
            j = match(x, j);
            continue;
        }
        if (is_p(token(x, j), "<")) {
            j = skip_angles(x, j, stop) - 1;
            continue;
        }
        if (token(x, j).kind == TK_IDENT) name_tok = j;
    }
    if (name_tok < 0) return p;
    p.name = token(x, name_tok).text;
    int type_e = name_tok;
    if (type_e - 2 >= k && is_p(token(x, type_e - 1), ".") &&
        (is_w(token(x, type_e - 2), "this") || is_w(token(x, type_e - 2), "super"))) {
        type_e -= 2;
    }
    p.type = src_no_comments(x, k, type_e);
    // A function-typed parameter `int f(int x)`.
    if (name_tok + 1 < stop && is_p(token(x, name_tok + 1), "(")) p.type = SV_LIT("Function");
    return p;
}

static StrView guess_type(Extractor *x, int a, int b) {
    int k = sig(x, a);
    if (k >= b) return SV_LIT("");
    if (is_w(token(x, k), "const") || is_w(token(x, k), "new") || is_w(token(x, k), "await")) k = next(x, k);
    if (k >= b) return SV_LIT("");
    Token t = token(x, k);
    if (t.kind == TK_STRING) return SV_LIT("String");
    if (t.kind == TK_NUMBER) {
        return sv_find_char(t.text, '.', 0) != SV_NPOS ||
                       (sv_find_any(t.text, "eE", 0) != SV_NPOS && !sv_starts_with(t.text, SV_LIT("0x")) &&
                        !sv_starts_with(t.text, SV_LIT("0X")))
                   ? SV_LIT("double")
                   : SV_LIT("int");
    }
    if (is_w(t, "true") || is_w(t, "false")) return SV_LIT("bool");
    if (is_p(t, "<")) {
        const int e = skip_angles(x, k, b);
        const StrView args = src(x, k, e);
        if (e < b && is_p(token(x, e), "[")) return indexed_concat(x->arena, SV_LIT("List"), args);
        if (e < b && is_p(token(x, e), "{"))
            return indexed_concat(x->arena, (sv_find_char(args, ',', 0) != SV_NPOS ? SV_LIT("Map") : SV_LIT("Set")),
                                  args);
        return SV_LIT("");
    }
    if (is_p(t, "[")) return SV_LIT("List");
    if (is_p(t, "{")) return SV_LIT("Map");
    if (t.kind == TK_IDENT && isupper((unsigned char)(t.text.ptr[0]))) {
        int j = next(x, k);
        if (j < b && is_p(token(x, j), "<")) j = skip_angles(x, j, b);
        if (j < b && is_p(token(x, j), "(")) {
            const int after = next(x, match(x, j));
            if (after >= b || is_p(token(x, after), ";") || is_p(token(x, after), ",")) return t.text;
        }
        if (j < b && is_p(token(x, j), ".")) {
            const int m = next(x, j), call = next(x, m);
            if (m < b && call < b && is_p(token(x, call), "(")) {
                // `T.named(...)`: a named constructor (lower-case) of T, or a static method of unknown type.
                {
                    Decls list = x->fd->decls;
                    for (size_t index = 0; index < list.len; index++) {
                        Decl d = list.items[index];
                        if (sv_eq(d.container, t.text) && sv_eq(d.name, token(x, m).text)) {
                            return d.kind == DK_CONSTRUCTOR ? t.text : d.type;
                        }
                    }
                }
                return SV_LIT("");
            }
            // `T.value`: an enum value or static constant of T.
            {
                Decls list = x->fd->decls;
                for (size_t index = 0; index < list.len; index++) {
                    Decl d = list.items[index];
                    if (sv_eq(d.container, t.text) && sv_eq(d.name, token(x, m).text)) return d.type;
                }
            }
        }
    }
    return SV_LIT("");
}

static void members(Extractor *x, int b, int e, StrView container, Ctx ctx, int depth) {
    Str doc = {0};
    int doc_end_line = -100;
    int i = b;
    while (i < e) {
        Token t = token(x, i);
        if (t.kind == TK_DOC) {
            const StrView body = doc_body(x->arena, t.text);
            if (t.line > doc_end_line + 1 || sv_starts_with(t.text, SV_LIT("/**"))) str_clear(&doc);
            if (doc.len) str_push(&doc, 10);
            str_append(&doc, body);
            doc_end_line = t.end_line;
            i++;
            continue;
        }
        if (t.kind == TK_COMMENT) {
            i++;
            continue;
        }
        if (is_p(t, ";")) {
            str_clear(&doc);
            i++;
            continue;
        }
        if (is_p(t, "@")) {
            int k = next(x, i);
            while (k < e && (token(x, k).kind == TK_IDENT || is_p(token(x, k), ".")))
                k = next(x, k);
            if (k < e && is_p(token(x, k), "(") && match(x, k) > k) k = next(x, match(x, k));
            i = k;
            continue;
        }
        const int next = declaration(x, i, e, container, ctx, indexed_take(x->arena, &doc), depth);
        str_clear(&doc);
        i = max_int(next, i + 1);
    }
    str_free(&doc);
}

static int declaration(Extractor *x, int i, int e, StrView container, Ctx ctx, StrView doc, int depth) {
    const int start = i;
    bool is_static = false, is_factory = false, is_const = false;

    while (i < e && token(x, i).kind == TK_IDENT && modifier(token(x, i).text)) {
        // `final` and `const` also start a variable; `final class` is a class modifier.
        if (sv_eq_cstr(token(x, i).text, "static")) is_static = true;
        if (sv_eq_cstr(token(x, i).text, "factory")) is_factory = true;
        if (sv_eq_cstr(token(x, i).text, "const")) is_const = true;
        const int n = next(x, i);
        // `final`/`const`/`late` followed by `=`/`;` would be a variable named so: not Dart.
        if (n >= e || is_p(token(x, n), "(") || is_p(token(x, n), "=") || is_p(token(x, n), ";") ||
            is_p(token(x, n), "<") || is_p(token(x, n), "."))
            break;
        i = n;
    }
    if (i >= e) return e;
    Token t = token(x, i);
    if (t.kind != TK_IDENT) {
        // Not a declaration: skip a bracketed group or one token.
        if ((is_p(t, "{") || is_p(t, "(") || is_p(t, "[")) && match(x, i) > i) return match(x, i) + 1;
        return i + 1;
    }
    StrView w = t.text;
    if (ctx == CTX_TOP && (sv_eq_cstr(w, "import") || sv_eq_cstr(w, "export"))) {
        Import im = {0};
        im.is_export = sv_eq_cstr(w, "export");
        int k = next(x, i);
        if (k < e && token(x, k).kind == TK_STRING) im.uri = string_value(token(x, k).text);
        const int semi = skip_expr(x, i, e, false);
        for (int j = k; j < semi; j++) {
            if (is_w(token(x, j), "as") && j + 1 < semi) im.prefix = token(x, j + 1).text;
        }
        if (im.uri.len) arena_push(x->arena, &x->fd->imports, im);
        return semi + 1;
    }
    if (ctx == CTX_TOP && sv_eq_cstr(w, "part")) {
        const int k = next(x, i);
        if (k < e && token(x, k).kind == TK_STRING)
            arena_push(x->arena, &x->fd->parts, string_value(token(x, k).text));
        return skip_expr(x, i, e, false) + 1;
    }
    if (ctx == CTX_TOP && sv_eq_cstr(w, "library")) return skip_expr(x, i, e, false) + 1;
    if (sv_eq_cstr(w, "class") ||
        (sv_eq_cstr(w, "mixin") && !(next(x, i) < e && is_w(token(x, next(x, i)), "class")))) {
        return class_like(x, start, i, e, sv_eq_cstr(w, "class") ? DK_CLASS : DK_MIXIN, container, doc, depth);
    }
    if (sv_eq_cstr(w, "mixin")) return class_like(x, start, next(x, i), e, DK_CLASS, container, doc, depth);
    if (sv_eq_cstr(w, "enum")) return parse_enum(x, start, i, e, container, doc, depth);
    if (sv_eq_cstr(w, "extension")) {
        const int n = next(x, i);
        if (n < e && is_w(token(x, n), "type")) return ext_type(x, start, n, e, container, doc, depth);
        return extension(x, start, i, e, container, doc, depth);
    }
    if (sv_eq_cstr(w, "typedef")) return parse_typedef(x, start, i, e, container, doc, depth);
    return member(x, start, i, e, container, ctx, doc, depth, is_static, is_factory, is_const);
}

static void set_signature(Extractor *x, Decl *d, int start, int end_excl) {
    StrView s = src_no_comments(x, start, end_excl);
    if (s.len > 400) s = indexed_concat(x->arena, sv_sub(s, 0, 400), SV_LIT(" …"));
    d->signature = s;
}

static IndexedStrings supers(Extractor *x, int a, int b) {
    IndexedStrings out = {0};
    bool in_clause = false;
    for (int k = a; k < b; k++) {
        Token t = token(x, k);
        if (is_comment(t)) continue;
        if (is_w(t, "extends") || is_w(t, "with") || is_w(t, "implements") || is_w(t, "on")) {
            in_clause = true;
            continue;
        }
        if (is_p(t, "<")) {
            k = skip_angles(x, k, b) - 1;
            continue;
        }
        if (is_p(t, "(") && match(x, k) > k) {
            k = match(x, k);
            continue;
        }
        if (in_clause && t.kind == TK_IDENT) {
            // `prefix.Type`: the last segment.
            int j = k;
            while (j + 2 < b && is_p(token(x, j + 1), ".") && token(x, j + 2).kind == TK_IDENT)
                j += 2;
            arena_push(x->arena, &out, token(x, j).text);
            k = j;
            // Until the next `,` or clause keyword.
            in_clause = false;
            for (int m = k + 1; m < b; m++) {
                if (is_p(token(x, m), "<")) {
                    m = skip_angles(x, m, b) - 1;
                    continue;
                }
                if (is_p(token(x, m), ",")) {
                    in_clause = true;
                    k = m;
                    break;
                }
                if (token(x, m).kind == TK_IDENT) {
                    k = m - 1;
                    break;
                }
            }
        }
    }
    return out;
}

static int class_like(Extractor *x, int start, int kw, int e, DeclKind kind, StrView container, StrView doc,
                      int depth) {
    const int name_tok = next(x, kw);
    if (name_tok >= e || token(x, name_tok).kind != TK_IDENT) return name_tok;
    int k = next(x, name_tok);
    while (k < e && !is_p(token(x, k), "{") && !is_p(token(x, k), ";")) {
        if ((is_p(token(x, k), "(") || is_p(token(x, k), "[")) && match(x, k) > k) k = match(x, k);
        k++;
    }
    Decl d = make(x, kind, name_tok, container, doc, depth);
    set_signature(x, &d, start, k);
    d.supers = supers(x, next(x, name_tok), k);
    if (k < e && is_p(token(x, k), "{") && match(x, k) > k) {
        d.body_end_line = token(x, match(x, k)).line;
        arena_push(x->arena, &x->fd->decls, d);
        members(x, k + 1, match(x, k), d.name, CTX_CLASS, depth + 1);
        return match(x, k) + 1;
    }
    arena_push(x->arena, &x->fd->decls, d);
    return k + 1;
}

static int parse_enum(Extractor *x, int start, int kw, int e, StrView container, StrView doc, int depth) {
    const int name_tok = next(x, kw);
    if (name_tok >= e || token(x, name_tok).kind != TK_IDENT) return name_tok;
    int k = next(x, name_tok);
    while (k < e && !is_p(token(x, k), "{") && !is_p(token(x, k), ";"))
        k++;
    Decl d = make(x, DK_ENUM, name_tok, container, doc, depth);
    set_signature(x, &d, start, k);
    d.supers = supers(x, next(x, name_tok), k);
    if (k >= e || !is_p(token(x, k), "{") || match(x, k) < k) {
        arena_push(x->arena, &x->fd->decls, d);
        return k + 1;
    }
    const int close = match(x, k);
    d.body_end_line = token(x, close).line;
    arena_push(x->arena, &x->fd->decls, d);
    // The values, up to `;` or the end.
    Str vdoc = {0};
    int j = k + 1;
    while (j < close) {
        Token t = token(x, j);
        if (t.kind == TK_DOC) {
            if (vdoc.len) str_push(&vdoc, 10);
            str_append(&vdoc, doc_body(x->arena, t.text));
            j++;
            continue;
        }
        if (t.kind == TK_COMMENT || is_p(t, ",")) {
            j++;
            continue;
        }
        if (is_p(t, "@")) {
            int m = next(x, j);
            while (m < close && (token(x, m).kind == TK_IDENT || is_p(token(x, m), ".")))
                m = next(x, m);
            if (m < close && is_p(token(x, m), "(") && match(x, m) > m) m = next(x, match(x, m));
            j = m;
            continue;
        }
        if (is_p(t, ";")) {
            members(x, j + 1, close, d.name, CTX_ENUM, depth + 1);
            break;
        }
        if (t.kind != TK_IDENT) {
            j++;
            continue;
        }
        Decl v = make(x, DK_ENUMVALUE, j, d.name, indexed_take(x->arena, &vdoc), depth + 1);
        v.type = d.name;
        v.is_static = true;
        int m = next(x, j);
        while (m < close && !is_p(token(x, m), ",") && !is_p(token(x, m), ";")) {
            if ((is_p(token(x, m), "(") || is_p(token(x, m), "[") || is_p(token(x, m), "{")) && match(x, m) > m)
                m = match(x, m);
            m++;
        }
        set_signature(x, &v, j, m);
        arena_push(x->arena, &x->fd->decls, v);
        j = m;
    }
    str_free(&vdoc);
    return close + 1;
}

static int extension(Extractor *x, int start, int kw, int e, StrView container, StrView doc, int depth) {
    int k = next(x, kw);
    int name_tok = -1;
    if (k < e && token(x, k).kind == TK_IDENT && !sv_eq_cstr(token(x, k).text, "on")) {
        name_tok = k;
        k = next(x, k);
    }
    while (k < e && !is_w(token(x, k), "on") && !is_p(token(x, k), "{"))
        k++;
    StrView on = {0};
    if (k < e && is_w(token(x, k), "on")) {
        int j = next(x, k);
        while (j + 2 < e && is_p(token(x, j + 1), ".") && token(x, j + 2).kind == TK_IDENT)
            j += 2;
        if (j < e) on = token(x, j).text;
    }
    while (k < e && !is_p(token(x, k), "{"))
        k++;
    Decl d = make(x, DK_EXTENSION, name_tok >= 0 ? name_tok : kw, container, doc, depth);
    if (name_tok < 0) d.name = indexed_concat(x->arena, SV_LIT("on "), on);
    d.ext_on = on;
    set_signature(x, &d, start, k);
    if (k < e && match(x, k) > k) {
        d.body_end_line = token(x, match(x, k)).line;
        arena_push(x->arena, &x->fd->decls, d);
        members(x, k + 1, match(x, k), d.name, CTX_EXTENSION, depth + 1);
        return match(x, k) + 1;
    }
    arena_push(x->arena, &x->fd->decls, d);
    return k + 1;
}

static int ext_type(Extractor *x, int start, int type_kw, int e, StrView container, StrView doc, int depth) {
    int k = next(x, type_kw);
    if (k < e && is_w(token(x, k), "const")) k = next(x, k);
    if (k >= e || token(x, k).kind != TK_IDENT) return k;
    const int name_tok = k;
    k = next(x, k);
    if (k < e && is_p(token(x, k), "<")) k = skip_angles(x, k, e);
    Decl d = make(x, DK_EXTTYPE, name_tok, container, doc, depth);
    int rep_open = -1;
    if (k < e && is_p(token(x, k), "(") && match(x, k) > k) {
        rep_open = k;
        k = match(x, k) + 1;
    }
    int body = k;
    while (body < e && !is_p(token(x, body), "{") && !is_p(token(x, body), ";"))
        body++;
    set_signature(x, &d, start, body);
    d.supers = supers(x, k, body);
    if (body < e && is_p(token(x, body), "{") && match(x, body) > body) d.body_end_line = token(x, match(x, body)).line;
    arena_push(x->arena, &x->fd->decls, d);
    if (rep_open >= 0) {
        {
            Params list = parse_params(x, rep_open, match(x, rep_open));
            for (size_t index = 0; index < list.len; index++) {
                Param p = list.items[index];
                for (int j = rep_open; j < match(x, rep_open); j++) {
                    if (token(x, j).kind == TK_IDENT && sv_eq(token(x, j).text, p.name)) {
                        Decl f = make(x, DK_FIELD, j, d.name, SV_LIT(""), depth + 1);
                        f.type = p.type;
                        f.signature = indexed_concat(
                            x->arena,
                            indexed_concat(x->arena, indexed_concat(x->arena, SV_LIT("final "), p.type), SV_LIT(" ")),
                            p.name);
                        arena_push(x->arena, &x->fd->decls, f);
                        break;
                    }
                }
            }
        }
    }
    if (body < e && is_p(token(x, body), "{") && match(x, body) > body) {
        members(x, body + 1, match(x, body), d.name, CTX_CLASS, depth + 1);
        return match(x, body) + 1;
    }
    return body + 1;
}

static int parse_typedef(Extractor *x, int start, int kw, int e, StrView container, StrView doc, int depth) {
    const int semi = skip_expr(x, kw, e, false);
    int name_tok = -1;
    int eq = -1;
    for (int k = kw + 1; k < semi; k++) {
        if (is_p(token(x, k), "=")) {
            eq = k;
            break;
        }
    }
    if (eq >= 0) {
        name_tok = sig(x, kw + 1);
    } else {
        for (int k = kw + 1; k < semi; k++) {
            if (is_p(token(x, k), "(")) {
                if (k - 1 > kw && token(x, k - 1).kind == TK_IDENT) name_tok = k - 1;
                break;
            }
            if (is_p(token(x, k), "<")) k = skip_angles(x, k, semi) - 1;
        }
    }
    if (name_tok >= 0 && name_tok < semi && token(x, name_tok).kind == TK_IDENT) {
        Decl d = make(x, DK_TYPEDEF, name_tok, container, doc, depth);
        set_signature(x, &d, start, semi);
        if (eq >= 0) d.type = src_no_comments(x, eq + 1, semi);
        arena_push(x->arena, &x->fd->decls, d);
    }
    return semi + 1;
}

static int body(Extractor *x, int k, int e, Decl *d) {
    k = sig(x, k);
    while (k < e && (is_w(token(x, k), "async") || is_w(token(x, k), "sync") || is_p(token(x, k), "*")))
        k = next(x, k);
    if (k < e && (is_p(token(x, k), ":") || is_p(token(x, k), "="))) {
        // Initializers or a redirection, up to the body.
        int j = k + 1;
        while (j < e && !is_p(token(x, j), "{") && !is_p(token(x, j), "=>") && !is_p(token(x, j), ";")) {
            if ((is_p(token(x, j), "(") || is_p(token(x, j), "[")) && match(x, j) > j) j = match(x, j);
            j++;
        }
        k = j;
    }
    if (k >= e) return e;
    if (is_p(token(x, k), "{") && match(x, k) > k) {
        d->body_open = k;
        d->body_close = match(x, k);
        d->body_end_line = token(x, match(x, k)).line;
        return match(x, k) + 1;
    }
    if (is_p(token(x, k), "=>")) {
        const int semi = skip_expr(x, k + 1, e, false);
        d->body_open = k;
        d->body_close = min_int(semi, e - 1);
        d->body_end_line = token(x, min_int(semi, count(x) - 1)).line;
        return semi + 1;
    }
    if (is_p(token(x, k), ";")) return k + 1;
    return k;
}

static int member(Extractor *x, int start, int i, int e, StrView container, Ctx ctx, StrView doc, int depth,
                  bool is_static, bool is_factory, bool is_const) {
    // The header up to its terminator.
    int j = i;
    int get_tok = -1, set_tok = -1, op_tok = -1;
    while (j < e) {
        Token t = token(x, j);
        if (is_comment(t)) {
            j++;
            continue;
        }
        if (t.kind == TK_PUNCT) {
            if (sv_eq_cstr(t.text, "<")) {
                j = skip_angles(x, j, e);
                continue;
            }
            if (sv_eq_cstr(t.text, "(") || sv_eq_cstr(t.text, "=") || sv_eq_cstr(t.text, ";") ||
                sv_eq_cstr(t.text, ",") || sv_eq_cstr(t.text, "{") || sv_eq_cstr(t.text, "=>") ||
                sv_eq_cstr(t.text, "}") || sv_eq_cstr(t.text, ")") || sv_eq_cstr(t.text, "]")) {
                break;
            }
        }
        if (t.kind == TK_IDENT && j > i - 1) {
            const int n = next(x, j);
            const bool name_follows = n < e && token(x, n).kind == TK_IDENT;
            if (sv_eq_cstr(t.text, "get") && name_follows && get_tok < 0) get_tok = j;
            if (sv_eq_cstr(t.text, "set") && name_follows && set_tok < 0) set_tok = j;
            if (sv_eq_cstr(t.text, "operator") && op_tok < 0 && n < e && !is_p(token(x, n), "(") &&
                !is_p(token(x, n), "=") && !is_p(token(x, n), ";")) {
                op_tok = j;
                // The operator's own token(s), up to `(`.
                int m = n;
                while (m < e && !is_p(token(x, m), "("))
                    m++;
                j = m;
                break;
            }
        }
        j++;
    }
    if (j >= e) return e;
    Token term = token(x, j);
    if (op_tok >= 0 && is_p(term, "(") && match(x, j) > j) {
        Decl d = make(x, DK_OPERATOR, op_tok, container, doc, depth);
        d.name = indexed_concat(x->arena, SV_LIT("operator "), src(x, next(x, op_tok), j));
        d.type = src_no_comments(x, i, op_tok);
        d.params = parse_params(x, j, match(x, j));
        d.has_params = true;
        set_signature(x, &d, start, match(x, j) + 1);
        const int end = body(x, match(x, j) + 1, e, &d);
        arena_push(x->arena, &x->fd->decls, d);
        return end;
    }
    if (get_tok >= 0 && (is_p(term, "{") || is_p(term, "=>") || is_p(term, ";"))) {
        const int name_tok = next(x, get_tok);
        Decl d = make(x, DK_GETTER, name_tok, container, doc, depth);
        d.type = src_no_comments(x, i, get_tok);
        d.is_static = is_static;
        set_signature(x, &d, start, name_tok + 1);
        const int end = body(x, j, e, &d);
        arena_push(x->arena, &x->fd->decls, d);
        return end;
    }
    if (is_p(term, "(") && match(x, j) > j) {
        int name_tok = j - 1;
        while (name_tok > i && is_comment(token(x, name_tok)))
            name_tok--;
        if (name_tok < i || token(x, name_tok).kind != TK_IDENT) return match(x, j) + 1;
        DeclKind kind = ctx == CTX_TOP ? DK_FUNCTION : DK_METHOD;
        int type_s = i, type_e = name_tok;
        if (set_tok >= 0 && set_tok + 1 <= name_tok) {
            kind = DK_SETTER;
            type_e = set_tok;
        } else if (container.len && ctx != CTX_TOP) {
            // `Class(`, `Class.named(`, `factory Class.named(`.
            if (name_tok - 2 >= i && is_p(token(x, name_tok - 1), ".") &&
                sv_eq(token(x, name_tok - 2).text, container)) {
                kind = DK_CONSTRUCTOR;
                type_e = name_tok - 2;
            } else if (sv_eq(token(x, name_tok).text, container)) {
                kind = DK_CONSTRUCTOR;
                type_e = name_tok;
            }
        }
        Decl d = make(x, kind, name_tok, container, doc, depth);
        d.is_static = is_static;
        d.is_factory = is_factory;
        if (kind == DK_CONSTRUCTOR) {
            d.type = container;
            (void)is_const;
        } else {
            d.type = src_no_comments(x, type_s, type_e);
        }
        d.params = parse_params(x, j, match(x, j));
        d.has_params = true;
        set_signature(x, &d, start, match(x, j) + 1);
        const int end = body(x, match(x, j) + 1, e, &d);
        arena_push(x->arena, &x->fd->decls, d);
        return end;
    }
    if (is_p(term, "=") || is_p(term, ";") || is_p(term, ",")) {
        int name_tok = j - 1;
        while (name_tok > i && is_comment(token(x, name_tok)))
            name_tok--;
        if (name_tok < i || token(x, name_tok).kind != TK_IDENT || is_reserved(token(x, name_tok).text)) {
            return skip_expr(x, j, e, false) + 1;
        }
        const DeclKind kind = ctx == CTX_TOP ? DK_VARIABLE : DK_FIELD;
        int type_s = i;
        while (type_s < name_tok && token(x, type_s).kind == TK_IDENT &&
               (sv_eq_cstr(token(x, type_s).text, "var") || sv_eq_cstr(token(x, type_s).text, "final") ||
                sv_eq_cstr(token(x, type_s).text, "const") || sv_eq_cstr(token(x, type_s).text, "late") ||
                sv_eq_cstr(token(x, type_s).text, "static") || sv_eq_cstr(token(x, type_s).text, "covariant") ||
                sv_eq_cstr(token(x, type_s).text, "external") || sv_eq_cstr(token(x, type_s).text, "abstract"))) {
            type_s = next(x, type_s);
        }
        const StrView type = src_no_comments(x, type_s, name_tok);
        const StrView head = src_no_comments(x, start, name_tok);
        int k = j;
        int cur = name_tok;
        while (true) {
            Decl d = make(x, kind, cur, container, doc, depth);
            d.is_static = is_static || ctx == CTX_TOP;
            d.type = type;
            int end_init = k;
            if (k < e && is_p(token(x, k), "=")) {
                end_init = skip_expr(x, k + 1, e, true);
                if ((!d.type.len)) d.type = guess_type(x, k + 1, end_init);
                StrView init = src_no_comments(x, k + 1, end_init);
                if (init.len > 60) init = indexed_concat(x->arena, sv_sub(init, 0, 57), SV_LIT("..."));
                d.signature = indexed_concat(
                    x->arena,
                    indexed_concat(
                        x->arena,
                        indexed_concat(x->arena,
                                       indexed_concat(x->arena, head, ((!head.len) ? SV_LIT("") : SV_LIT(" "))),
                                       token(x, cur).text),
                        SV_LIT(" = ")),
                    init);
            } else {
                d.signature =
                    indexed_concat(x->arena, indexed_concat(x->arena, head, ((!head.len) ? SV_LIT("") : SV_LIT(" "))),
                                   token(x, cur).text);
            }
            arena_push(x->arena, &x->fd->decls, d);
            k = end_init;
            if (k < e && is_p(token(x, k), ",")) {
                const int n = next(x, k);
                if (n < e && token(x, n).kind == TK_IDENT) {
                    cur = n;
                    k = next(x, n);
                    continue;
                }
            }
            break;
        }
        return k < e && is_p(token(x, k), ";") ? k + 1 : k + 1;
    }
    if ((is_p(term, "{") || is_p(term, "(") || is_p(term, "[")) && match(x, j) > j) return match(x, j) + 1;
    return j + 1;
}

static StrView type_text(Extractor *x, int a, int b) {
    return src_no_comments(x, a, b);
}

static int type_end(Extractor *x, int k, int limit) {
    if (k >= limit || token(x, k).kind != TK_IDENT) return -1;
    int j = k;
    while (j + 2 < limit && is_p(token(x, j + 1), ".") && token(x, j + 2).kind == TK_IDENT)
        j += 2;
    j++;
    if (j < limit && is_p(token(x, j), "<")) j = skip_angles(x, j, limit);
    if (j < limit && is_w(token(x, j), "Function") && j + 1 < limit && is_p(token(x, j + 1), "(") &&
        match(x, j + 1) > j) {
        j = match(x, j + 1) + 1;
    }
    if (j < limit && is_p(token(x, j), "?")) j++;
    return j;
}

static void add_local(Extractor *x, int name_tok, StrView type, int scope_e, int init_s, int init_e, bool element) {
    Local l = {.init_s = -1, .init_e = -1};
    l.name = token(x, name_tok).text;
    l.type = type;
    l.decl_tok = name_tok;
    l.scope_s = name_tok;
    l.scope_e = scope_e;
    l.init_s = init_s;
    l.init_e = init_e;
    l.element = element;
    arena_push(x->arena, &x->locals, l);
}

static int var_decl(Extractor *x, int k, int limit, int scope_e, StrView declared_type) {
    // A pattern: `var (a, b) = r;`.
    if (k < limit && (is_p(token(x, k), "(") || is_p(token(x, k), "[") || is_p(token(x, k), "{")) && match(x, k) > k) {
        const int close = match(x, k);
        for (int m = k + 1; m < close; m++) {
            if (token(x, m).kind == TK_IDENT && !is_reserved(token(x, m).text) && !sv_eq_cstr(token(x, m).text, "_") &&
                m + 1 <= close &&
                (is_p(token(x, m + 1), ",") || is_p(token(x, m + 1), ")") || is_p(token(x, m + 1), "]") ||
                 is_p(token(x, m + 1), "}"))) {
                add_local(x, m, SV_LIT(""), scope_e, -1, -1, false);
            }
        }
        return skip_expr(x, close + 1, limit, false);
    }
    while (k < limit && token(x, k).kind == TK_IDENT) {
        const int name_tok = k;
        int n = next(x, k);
        int init_s = -1, init_e = -1;
        if (n < limit && is_p(token(x, n), "=")) {
            init_s = n + 1;
            init_e = skip_expr(x, n + 1, limit, true);
            n = init_e;
        }
        add_local(x, name_tok, declared_type, scope_e, init_s, init_e, false);
        if (n < limit && is_p(token(x, n), ",")) {
            k = next(x, n);
            continue;
        }
        return n;
    }
    return k;
}

static bool statement_start(Extractor *x, int k, int a) {
    int p = k - 1;
    while (p > a && is_comment(token(x, p)))
        p--;
    if (p <= a) return true;
    Token t = token(x, p);
    return is_p(t, "{") || is_p(t, "}") || is_p(t, ";") || is_p(t, ":") || is_w(t, "else") || is_p(t, "=>");
}

static void parse_locals(Extractor *x, int a, int b) {
    if (a < 0 || b <= a) return;
    // Brace scopes inside [a, b): a stack of enclosing `{` closes.
    Indices scope_stack = {0};
    arena_push(x->arena, &scope_stack, b);
    for (int k = a + 1; k < b; k++) {
        Token t = token(x, k);
        if (is_comment(t)) continue;
        if (is_p(t, "{")) {
            arena_push(x->arena, &scope_stack, match(x, k) > k ? match(x, k) : b);
            continue;
        }
        if (is_p(t, "}")) {
            if (scope_stack.len > 1) scope_stack.len--;
            continue;
        }
        const int scope_e = scope_stack.items[scope_stack.len - 1];
        if (t.kind == TK_IDENT && !t.interp && statement_start(x, k, a)) {
            if (sv_eq_cstr(t.text, "var") || sv_eq_cstr(t.text, "final") || sv_eq_cstr(t.text, "const") ||
                sv_eq_cstr(t.text, "late")) {
                int m = next(x, k);
                if (sv_eq_cstr(t.text, "late") && m < b && (is_w(token(x, m), "final") || is_w(token(x, m), "var")))
                    m = next(x, m);
                StrView type = {0};
                const int te = type_end(x, m, b);
                if (te > m && te < b && token(x, te).kind == TK_IDENT) {
                    type = type_text(x, m, te);
                    m = te;
                }
                k = max_int(k, var_decl(x, m, b, scope_e, type) - 1);
                continue;
            }
            if (!is_reserved(t.text) && !sv_eq_cstr(t.text, "return") && !sv_eq_cstr(t.text, "yield") &&
                !sv_eq_cstr(t.text, "throw")) {
                const int te = type_end(x, k, b);
                if (te > k && te < b && token(x, te).kind == TK_IDENT && !is_reserved(token(x, te).text)) {
                    const int after = next(x, te);
                    if (after < b &&
                        (is_p(token(x, after), "=") || is_p(token(x, after), ";") || is_p(token(x, after), ","))) {
                        k = max_int(k, var_decl(x, te, b, scope_e, type_text(x, k, te)) - 1);
                        continue;
                    }
                    if (after < b && is_p(token(x, after), "(") && match(x, after) > after) {
                        // A local function: its name, then its parameters for its body.
                        const int body = next(x, match(x, after));
                        if (body < b && (is_p(token(x, body), "{") || is_p(token(x, body), "=>") ||
                                         is_w(token(x, body), "async"))) {
                            Local l = {.init_s = -1, .init_e = -1};
                            l.name = token(x, te).text;
                            l.type = type_text(x, k, te);
                            l.decl_tok = te;
                            l.scope_s = te;
                            l.scope_e = scope_e;
                            arena_push(x->arena, &x->locals, l);
                            closure_params(x, after, b);
                        }
                    }
                } else if (te == k + 1 && te < b && is_p(token(x, te), "(") && match(x, te) > te) {
                    // `name(params) {` without a return type: a local function only when a body follows.
                    const int body = next(x, match(x, te));
                    if (body < b && is_p(token(x, body), "{") && !is_reserved(t.text)) {
                        int p = k - 1;
                        while (p > a && is_comment(token(x, p)))
                            p--;
                        if (p >= a && (is_p(token(x, p), "{") || is_p(token(x, p), "}") || is_p(token(x, p), ";"))) {
                            Local l = {.init_s = -1, .init_e = -1};
                            l.name = t.text;
                            l.decl_tok = k;
                            l.scope_s = k;
                            l.scope_e = scope_e;
                            arena_push(x->arena, &x->locals, l);
                        }
                    }
                }
            }
        }
        if (is_w(t, "for")) {
            const int open = next(x, k);
            if (open < b && is_p(token(x, open), "(") && match(x, open) > open) {
                const int close = match(x, open);
                int body_end = next(x, close);
                if (body_end < b && is_p(token(x, body_end), "{") && match(x, body_end) > body_end) {
                    body_end = match(x, body_end);
                } else {
                    body_end = skip_expr(x, body_end, b, false);
                }
                int m = next(x, open);
                StrView type = {0};
                if (m < close && (is_w(token(x, m), "var") || is_w(token(x, m), "final"))) m = next(x, m);
                const int te = type_end(x, m, close);
                if (te > m && te < close && token(x, te).kind == TK_IDENT && !is_w(token(x, te), "in")) {
                    type = type_text(x, m, te);
                    m = te;
                }
                if (m < close && (is_p(token(x, m), "(") || is_p(token(x, m), "[")) && match(x, m) > m) {
                    for (int q = m + 1; q < match(x, m); q++) {
                        if (token(x, q).kind == TK_IDENT && !is_reserved(token(x, q).text) &&
                            (is_p(token(x, q + 1), ",") || is_p(token(x, q + 1), ")") || is_p(token(x, q + 1), "]"))) {
                            add_local(x, q, SV_LIT(""), body_end, -1, -1, false);
                        }
                    }
                } else if (m < close && token(x, m).kind == TK_IDENT && !is_reserved(token(x, m).text)) {
                    const int n = next(x, m);
                    if (n < close && is_w(token(x, n), "in")) {
                        add_local(x, m, type, body_end, n + 1, close, (!type.len));
                    } else if (n < close &&
                               (is_p(token(x, n), "=") || is_p(token(x, n), ";") || is_p(token(x, n), ","))) {
                        var_decl(x, m, close, body_end, type);
                    }
                }
            }
        }
        if (is_w(t, "catch")) {
            const int open = next(x, k);
            if (open < b && is_p(token(x, open), "(") && match(x, open) > open) {
                const int close = match(x, open);
                const int body = next(x, close);
                const int end = body < b && match(x, body) > body ? match(x, body) : scope_e;
                int idx = 0;
                for (int q = open + 1; q < close; q++) {
                    if (token(x, q).kind == TK_IDENT) {
                        add_local(x, q, idx == 1 ? SV_LIT("StackTrace") : SV_LIT(""), end, -1, -1, false);
                        idx++;
                    }
                }
            }
        }
        if (is_p(t, "(") && match(x, k) > k) {
            int p = k - 1;
            while (p > a && is_comment(token(x, p)))
                p--;
            Token prev = token(x, p);
            const bool call_like = (prev.kind == TK_IDENT && !is_w(prev, "return") && !is_w(prev, "await") &&
                                    !is_w(prev, "yield") && !is_w(prev, "else") && !is_w(prev, "in")) ||
                                   is_p(prev, ")") || is_p(prev, "]") || is_p(prev, ">");
            if (!call_like) {
                int after = next(x, match(x, k));
                while (after < b && (is_w(token(x, after), "async") || is_w(token(x, after), "sync") ||
                                     is_p(token(x, after), "*"))) {
                    after = next(x, after);
                }
                if (after < b && (is_p(token(x, after), "=>") || is_p(token(x, after), "{"))) closure_params(x, k, b);
            }
        }
    }
}

static void closure_params(Extractor *x, int open, int b) {
    const int close = match(x, open);
    int after = next(x, close);
    while (after < b && (is_w(token(x, after), "async") || is_w(token(x, after), "sync") || is_p(token(x, after), "*")))
        after = next(x, after);
    int end;
    if (after < b && is_p(token(x, after), "{") && match(x, after) > after) {
        end = match(x, after);
    } else {
        end = skip_expr(x, after + 1, b, true);
    }
    {
        Params list = parse_params(x, open, close);
        for (size_t index = 0; index < list.len; index++) {
            Param p = list.items[index];
            if ((!p.name.len)) continue;
            for (int q = open + 1; q < close; q++) {
                if (token(x, q).kind == TK_IDENT && sv_eq(token(x, q).text, p.name)) {
                    Local l = {.init_s = -1, .init_e = -1};
                    l.name = p.name;
                    l.type = p.type;
                    l.param = true;
                    l.decl_tok = q;
                    l.scope_s = open;
                    l.scope_e = end;
                    arena_push(x->arena, &x->locals, l);
                    break;
                }
            }
        }
    }
}
void dart_extract(FileDecls *f, Doc *doc, StrView text) {
    Extractor x = {
        .arena = &f->arena, .text = text, .toks = dart_lex(&f->arena, text), .fd = f, .document = doc != NULL};
    Indices encl = {0};
    brackets(x.arena, x.toks, &x.match, &encl);
    run(&x);
    if (doc) {
        doc->toks = x.toks;
        doc->match = x.match;
        doc->encl = encl;
        doc->locals = x.locals;
    }
}
