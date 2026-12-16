// mep's Scheme language server, analysis half: see scheme_lsp.h.
//
// The document is read by scheme_reader.h -- a reader that makes Guile's
// decisions, so its errors are Guile's own (same message, same
// line:column; tools/scheme_read_check.py holds it to that) -- and the
// tree is then walked once with a model of the core special forms (the
// define family, lambda/lambda*/case-lambda, the let family, do, receive,
// guard, case, syntax-rules/syntax-case, quasiquote, ice-9 match, records,
// Guile's module forms and R7RS/R6RS libraries) to build scopes, bindings
// and references. Everything else is a call: its operands are code.
//
// The lints, each calibrated on a corpus of Guile, Guix, Chibi, Chez and
// Gauche sources (`just lsp-lint-corpus scheme`):
//   - the reader's errors (unbalanced parentheses, bad `#` syntax, ...);
//   - duplicate-binding: a name bound twice by one let/letrec/do/lambda
//     list, or defined twice in one body -- Guile rejects both;
//   - unused-variable / unused-definition: a let-family or internal-define
//     binding nothing reads (`_`-prefixed names are exempt); an unused
//     parameter is only a hint;
//   - wrong-arity: a call of a procedure the file defines, or of one the
//     modules it imports export (scheme_lsp_names.h, generated from a
//     running Guile), with an argument count no definition accepts. Only
//     checked when every module the file imports is in that table, so a
//     name another module could be shadowing is never judged.
#include "scheme_lsp_internal.h"
#include "base/sort.h"
#include <string.h>
#include <stdlib.h>

const IndexedLanguage indexed_language = INDEXED_SCHEME;
const char indexed_name[] = "scheme";
typedef enum { MODE_CODE, MODE_TEMPLATE } Mode;
typedef struct {
    Arity arity;
    SchemeIndices names;
} FormalsInfo;
typedef struct {
    int name, formals;
    SchemeIndices outer;
} DefTarget;

SchemeVocabSpan scheme_vocab(StrView name) {
    const SchemeVocabEntry *lo = SchemeVocabBegin(), *hi = SchemeVocabEnd();
    while (lo < hi) {
        const SchemeVocabEntry *mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_from_cstr(mid->name), name) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    const SchemeVocabEntry *end = lo;
    while (end < SchemeVocabEnd() && sv_eq_cstr(name, end->name))
        end++;
    return (SchemeVocabSpan){lo, end};
}
static bool known_module(StrView key) {
    for (const SchemeVocabEntry *e = SchemeVocabBegin(); e != SchemeVocabEnd(); e++)
        if (sv_eq_cstr(key, e->module)) return true;
    return false;
}
bool scheme_has(IndexedStrings names, StrView key) {
    for (size_t i = 0; i < names.len; i++)
        if (sv_eq(names.items[i], key)) return true;
    return false;
}
static bool has_word(const char *const *words, size_t count, StrView name) {
    for (size_t i = 0; i < count; i++)
        if (sv_eq_cstr(name, words[i])) return true;
    return false;
}
static bool add_name(Arena *a, IndexedStrings *names, StrView name) {
    if (scheme_has(*names, name)) return false;
    arena_push(a, names, name);
    return true;
}
static bool accepts(Arity a, int n) {
    for (size_t i = 0; i < a.clauses.len; i++) {
        Clause c = a.clauses.items[i];
        if (n >= c.first && (c.second < 0 || n <= c.second)) return true;
    }
    return false;
}
static int by_clause(const void *left, const void *right, void *ctx) {
    (void)ctx;
    const Clause *a = left, *b = right;
    if (a->first != b->first) return a->first < b->first ? -1 : 1;
    return (a->second > b->second) - (a->second < b->second);
}
static StrView arity_text(IndexedDocument *d, Arity a) {
    Clauses cs = a.clauses;
    if (cs.len) {
        cs.items = arena_alloc(&d->arena, xmul(cs.len, sizeof(Clause)));
        memcpy(cs.items, a.clauses.items, cs.len * sizeof(Clause));
        sort_stable(cs.items, cs.len, sizeof(Clause), by_clause, NULL);
        size_t n = 1;
        for (size_t i = 1; i < cs.len; i++)
            if (by_clause(&cs.items[i], &cs.items[n - 1], NULL)) cs.items[n++] = cs.items[i];
        cs.len = n;
    }
    Str out = {0};
    for (size_t i = 0; i < cs.len; i++) {
        Clause c = cs.items[i];
        if (i) str_append_cstr(&out, i + 1 == cs.len ? " or " : ", ");
        if (c.second < 0)
            str_appendf(&out, "at least %d", c.first);
        else if (c.first == c.second)
            str_appendf(&out, "%d", c.first);
        else
            str_appendf(&out, "%d%s%d", c.first, c.second == c.first + 1 ? " or " : " to ", c.second);
    }
    bool single = cs.len == 1 && cs.items[0].first == 1 && (cs.items[0].second == 1 || cs.items[0].second < 0);
    str_append_cstr(&out, single ? " argument" : " arguments");
    return indexed_take(&d->arena, &out);
}
static int smaller(int x, int y) {
    return x < y ? x : y;
}
static StrView integer_text(IndexedDocument *d, int n) {
    Str text = str_printf("%d", n);
    return indexed_take(&d->arena, &text);
}
static bool is_ignored_name(StrView n) {
    return !n.len || n.ptr[0] == '_' || sv_find(n, SV_LIT("::"), 0) != SV_NPOS;
}
static SchemeNode node_at(IndexedDocument *d, int i);
static int lookup(IndexedDocument *d, int scope, const StrView name);
static void add_occ(IndexedDocument *d, int node, int binding, bool def);
static void duplicates(IndexedDocument *d, const SchemeIndices names, StrView form, StrView what);
static void scan_imports(IndexedDocument *d, const SchemeIndices forms);
static void library_decls(IndexedDocument *d, int lib, size_t from, bool imports);
static void export_list(IndexedDocument *d, int list, size_t from);
static void document_from_comments(IndexedDocument *d, int name, int form);
static void declare_fn(IndexedDocument *d, int name, int form, int scope, int min, int max, const StrView origin);
static void declare_guix_record(IndexedDocument *d, int form, int scope);
static void declare_record(IndexedDocument *d, int form, int scope);
static void walk_body(IndexedDocument *d, const SchemeIndices forms, size_t from, int scope, bool top);
static void walk(IndexedDocument *d, int n, int scope, Mode m);
static void walk_prefix(IndexedDocument *d, int n, int scope, Mode m);
static void quasi(IndexedDocument *d, int n, int scope, int depth, bool gexp);
static void match_quasi(IndexedDocument *d, int n, int scope, SchemeIndices *bound);
static bool operands_are_code(IndexedDocument *d, int head, int b);
static void check_arity(IndexedDocument *d, int head, int b, int argc, bool keywords);
static void walk_form(IndexedDocument *d, int form, int scope);
static void walk_define(IndexedDocument *d, int form, int scope);
static void unused(IndexedDocument *d);
static StrView scheme_string_value(IndexedDocument *d, const StrView lit) {
    Str out = {0};
    size_t i = lit.len >= 2 && lit.ptr[0] == '"' ? 1 : 0;
    const size_t end = lit.len >= 2 && lit.ptr[lit.len - 1] == '"' ? lit.len - 1 : lit.len;
    for (; i < end; i++) {
        if (lit.ptr[i] != '\\' || i + 1 >= end) {
            str_push(&out, lit.ptr[i]);
            continue;
        }
        const char c = lit.ptr[++i];
        if (c == 'n')
            str_push(&out, '\n');
        else if (c == 't')
            str_push(&out, '\t');
        else if (c == 'r')
            str_push(&out, '\r');
        else if (c == '\n') { // a line continuation: the next line's leading blanks go too
            while (i + 1 < end && (lit.ptr[i + 1] == ' ' || lit.ptr[i + 1] == '\t'))
                i++;
        } else
            str_push(&out, c);
    }
    return indexed_take(&d->arena, &out);
}
static void run(IndexedDocument *d) {
    Scope top = {.parent = -1};
    top.range.end_line = (int)d->lines.len;
    arena_push(&d->arena, &d->scopes, top);
    scan_imports(d, d->read.top);
    walk_body(d, d->read.top, 0, 0, true);
    {
        SchemeIndices indices = d->export_nodes;
        for (size_t idx = 0; idx < indices.len; idx++) {
            int n = indices.items[idx];
            {
                const SchemeNode s = node_at(d, n);
                const int b = lookup(d, 0, s.name);
                if (b < 0) continue;
                d->bindings.items[(size_t)b].exported = true;
                add_occ(d, n, b, false);
            }
        }
    }
    unused(d);
}

static SchemeNode node_at(IndexedDocument *d, int i) {
    return *scheme_at(&d->read, i);
}
static bool is_sym(IndexedDocument *d, int i) {
    return i >= 0 && node_at(d, i).kind == SCM_SYMBOL;
}
static bool is_list(IndexedDocument *d, int i) {
    return i >= 0 && node_at(d, i).kind == SCM_LIST;
}
// #:name, or the old `:name` spelling module forms still accept.
static bool is_keyword(IndexedDocument *d, int i, const char *k) {
    if (i < 0) return false;
    const SchemeNode n = node_at(d, i);
    if (n.kind == SCM_KEYWORD) return sv_eq_cstr(n.name, k);
    return n.kind == SCM_SYMBOL && n.name.len > 1 && n.name.ptr[0] == ':' && sv_eq_cstr(sv_sub(n.name, 1, SV_NPOS), k);
}
static int kid(IndexedDocument *d, int n, size_t k) {
    const SchemeNode x = node_at(d, n);
    return k < x.kids.len ? x.kids.items[k] : -1;
}
static size_t nkids(IndexedDocument *d, int n) {
    return node_at(d, n).kids.len;
}
static StrView head_name(IndexedDocument *d, int n) {
    if (!is_list(d, n) || (!node_at(d, n).kids.len)) return SV_LIT("");
    const int h = node_at(d, n).kids.items[0];
    if (!is_sym(d, h)) return SV_LIT("");
    // GOOPS imported with `#:prefix goops:` (as Rosetta's generated modules do):
    // (goops:define-class ...) is define-class.
    const StrView name = node_at(d, h).name;
    const size_t colon = sv_rfind_char(name, ':');
    if (colon != SV_NPOS && colon > 0 && colon + 1 < name.len) {
        const StrView base = sv_sub(name, colon + 1, SV_NPOS);
        if (sv_eq_cstr(base, "define-class") || sv_eq_cstr(base, "define-generic") ||
            sv_eq_cstr(base, "define-accessor") || sv_eq_cstr(base, "define-method"))
            return base;
    }
    return name;
}

// The `;` comment lines directly above a form (no blank line between), without
// their semicolons: the documentation of a define-class or define-generic,
// which take no docstring.
static StrView leading_comment(IndexedDocument *d, int form) {
    const int first = node_at(d, form).range.line;
    IndexedStrings text = {0};
    for (int l = first - 1; l >= 0 && l < (int)d->lines.len; l--) {
        const StrView line = d->lines.items[(size_t)l];
        size_t i = 0;
        while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t'))
            i++;
        if (i == SV_NPOS || line.ptr[i] != ';') break;
        while (i < line.len && line.ptr[i] == ';')
            i++;
        if (i < line.len && line.ptr[i] == ' ') i++;
        arena_push(&d->arena, &text, sv_sub(line, i, SV_NPOS));
    }
    Str out = {0};
    for (size_t j = text.len; j-- > 0;) {
        if (out.len) str_push(&out, '\n');
        str_append(&out, text.items[j]);
    }
    return indexed_take(&d->arena, &out);
}

// Past the reader's first error the tree is a guess (a recovered list
// swallows what follows), so the lints stop there.
static bool after_read_error(IndexedDocument *d, int line, int col) {
    if ((!d->read.errors.len)) return false;
    const SchemeRange e = d->read.errors.items[0].range;
    return !pos_less(line, col, e.line, e.col);
}

static void diag(IndexedDocument *d, const SchemeRange r, int s, const StrView code, const StrView msg,
                 bool unnecessary) {
    if (after_read_error(d, r.line, r.col)) return;
    IndexedDiagnostic dg = {0};
    dg.range = to_lsp(r);
    dg.severity = s;
    dg.code = code;
    dg.message = msg;
    dg.unnecessary = unnecessary;
    arena_push(&d->arena, &d->diags, dg);
}

static StrView text(IndexedDocument *d, const SchemeRange r) {
    Str out = {0};
    for (int l = r.line; l <= r.end_line && l < (int)d->lines.len; l++) {
        const StrView s = d->lines.items[(size_t)l];
        const size_t a = l == r.line ? (size_t)(smaller(r.col, (int)s.len)) : 0;
        const size_t b = l == r.end_line ? (size_t)(smaller(r.end_col, (int)s.len)) : s.len;
        if (l != r.line) str_push(&out, ' ');
        if (b > a) str_append(&out, sv_sub(s, a, b - a));
    }
    Str squeezed = {0};
    bool space = false;
    for (size_t j = 0; j < out.len; j++) {
        char c = out.ptr[j];
        if (c == ' ' || c == '\t') {
            space = true;
            continue;
        }
        if (space && !(!squeezed.len) && squeezed.ptr[squeezed.len - 1] != '(') str_push(&squeezed, ' ');
        space = false;
        str_push(&squeezed, c);
    }
    str_free(&out);
    return indexed_take(&d->arena, &squeezed);
}

// --- Scopes and bindings ---

static int new_scope(IndexedDocument *d, int parent, const SchemeRange r) {
    Scope s = {0};
    s.parent = parent;
    s.range = r;
    arena_push(&d->arena, &d->scopes, s);
    return (int)d->scopes.len - 1;
}

static int lookup(IndexedDocument *d, int scope, const StrView name) {
    for (int s = scope; s >= 0; s = d->scopes.items[(size_t)s].parent) {
        const SchemeIndices bs = d->scopes.items[(size_t)s].bindings;
        for (size_t i = bs.len; i-- > 0;)
            if (sv_eq(d->bindings.items[(size_t)(bs.items[i])].name, name)) return bs.items[i];
    }
    return -1;
}

static int bind(IndexedDocument *d, int node, int scope, BK kind, const SchemeRange def_range, const StrView origin) {
    Binding b = {.def_count = 1};
    b.name = node_at(d, node).name;
    b.kind = kind;
    b.node = node;
    b.range = node_at(d, node).range;
    b.def_range = def_range;
    b.scope = scope;
    b.origin = origin;
    arena_push(&d->arena, &d->bindings, b);
    const int id = (int)d->bindings.len - 1;
    arena_push(&d->arena, &d->scopes.items[(size_t)scope].bindings, id);
    d->def_binding[node] = id;
    add_occ(d, node, id, true);
    return id;
}

static void add_occ(IndexedDocument *d, int node, int binding, bool def) {
    if (d->occ_of_node[node] >= 0) return;
    Occ o = {0};
    o.node = node;
    o.range = node_at(d, node).range;
    o.binding = binding;
    o.def = def;
    arena_push(&d->arena, &d->occs, o);
    d->occ_of_node[node] = (int)d->occs.len - 1;
}

// A reference to a symbol in code (or, leniently, in a syntax template).
static int ref(IndexedDocument *d, int node, int scope, bool write) {
    const SchemeNode s = node_at(d, node);
    const int b = lookup(d, scope, s.name);
    if (b < 0) return -1;
    Binding *bd = &d->bindings.items[(size_t)b];
    if (bd->node == node) return b;
    if (write) {
        bd->assigned = true;
    } else {
        bd->reads++;
    }
    add_occ(d, node, b, false);
    return b;
}

// --- Formals ---

// Reads a formals list without binding: (a b . c), args, (a #:optional (b 1) #:key c #:rest r).
static FormalsInfo formals(IndexedDocument *d, int node, size_t from, bool specializers) {
    FormalsInfo fi = {0};
    fi.arity.known = true;
    if (node < 0) return fi;
    if (is_sym(d, node)) {
        arena_push(&d->arena, &fi.names, node);
        arena_push(&d->arena, &fi.arity.clauses, ((Clause){0, -1}));
        return fi;
    }
    if (!is_list(d, node)) {
        fi.arity.known = false;
        return fi;
    }
    const SchemeNode l = node_at(d, node);
    int required = 0, optional = 0;
    bool rest = false, key = false;
    enum { Req, Opt, Key, Rest } state = Req;
    for (size_t k = from; k < l.kids.len; k++) {
        const int x = l.kids.items[k];
        const bool tail = l.dotted && k + 1 == l.kids.len;
        const SchemeNode n = node_at(d, x);
        if (n.kind == SCM_KEYWORD || (n.kind == SCM_SYMBOL && n.name.len > 1 && n.name.ptr[0] == ':')) {
            const StrView kw = n.kind == SCM_KEYWORD ? n.name : sv_sub(n.name, 1, SV_NPOS);
            if (n.kind == SCM_SYMBOL && !sv_eq_cstr(kw, "optional") && !sv_eq_cstr(kw, "key") &&
                !sv_eq_cstr(kw, "rest") && !sv_eq_cstr(kw, "allow-other-keys")) {
                fi.arity.known = false;
                continue;
            }
            if (sv_eq_cstr(kw, "optional"))
                state = Opt;
            else if (sv_eq_cstr(kw, "key"))
                state = Key, key = true;
            else if (sv_eq_cstr(kw, "rest"))
                state = Rest, rest = true;
            else if (sv_eq_cstr(kw, "allow-other-keys"))
                key = true;
            else
                fi.arity.known = false;
            continue;
        }
        int name = -1;
        if (n.kind == SCM_SYMBOL) {
            name = x;
        } else if (n.kind == SCM_LIST && !(!n.kids.len) && is_sym(d, n.kids.items[0]) &&
                   (state == Opt || state == Key || specializers)) {
            name = n.kids.items[0];
        } else {
            fi.arity.known = false;
            continue;
        }
        arena_push(&d->arena, &fi.names, name);
        if (tail) {
            rest = true;
            continue;
        }
        switch (state) {
            case Req: required++; break;
            case Opt: optional++; break;
            case Key: break;
            case Rest: break;
        }
    }
    arena_push(&d->arena, &fi.arity.clauses, ((Clause){required, rest || key ? -1 : required + optional}));
    return fi;
}

// Binds a formals list in `scope`, walking default values as code.
static void bind_formals(IndexedDocument *d, int node, size_t from, int scope, BK kind, const StrView origin,
                         bool specializers, StrView form) {
    if (node < 0) return;
    if (is_sym(d, node)) {
        bind(d, node, scope, kind, node_at(d, node).range, origin);
        return;
    }
    if (!is_list(d, node)) return;
    const SchemeNode l = node_at(d, node);
    bool defaults = false;
    SchemeIndices names = {0};
    for (size_t k = from; k < l.kids.len; k++) {
        const int x = l.kids.items[k];
        const SchemeNode n = node_at(d, x);
        if (n.kind == SCM_KEYWORD ||
            (n.kind == SCM_SYMBOL && (sv_eq_cstr(n.name, ":optional") || sv_eq_cstr(n.name, ":key") ||
                                      sv_eq_cstr(n.name, ":rest") || sv_eq_cstr(n.name, ":allow-other-keys")))) {
            if (sv_eq_cstr(n.name, "optional") || sv_eq_cstr(n.name, "key") || sv_eq_cstr(n.name, ":optional") ||
                sv_eq_cstr(n.name, ":key"))
                defaults = true;
            continue;
        }
        if (n.kind == SCM_SYMBOL) {
            arena_push(&d->arena, &names, x);
            bind(d, x, scope, kind, n.range, origin);
        } else if (n.kind == SCM_LIST && !(!n.kids.len) && is_sym(d, n.kids.items[0]) && (defaults || specializers)) {
            for (size_t j = 1; j < n.kids.len; j++)
                walk(d, n.kids.items[j], scope, MODE_CODE);
            arena_push(&d->arena, &names, n.kids.items[0]);
            bind(d, n.kids.items[0], scope, kind, n.range, origin);
        }
    }
    duplicates(d, names, form, SV_LIT("duplicate identifier in argument list"));
}

static void duplicates(IndexedDocument *d, const SchemeIndices names, StrView form, StrView what) {
    IndexedStrings seen = {0};
    {
        SchemeIndices indices = names;
        for (size_t idx = 0; idx < indices.len; idx++) {
            int n = indices.items[idx];
            {
                const StrView nm = node_at(d, n).name;
                if (!add_name(&d->arena, &seen, nm))
                    diag(d, node_at(d, n).range, 1, SV_LIT("duplicate-binding"),
                         indexed_concat(&d->arena, form, SV_LIT(": "), what, SV_LIT(": "), nm), false);
            }
        }
    }
}

// --- Imports ---

static StrView module_key(IndexedDocument *d, int spec) {
    // (srfi srfi-1), (rnrs base (6)), R7RS (srfi 1).
    if (!is_list(d, spec)) return SV_LIT("");
    IndexedStrings parts = {0};
    {
        SchemeIndices indices = node_at(d, spec).kids;
        for (size_t idx = 0; idx < indices.len; idx++) {
            int k = indices.items[idx];
            {
                const SchemeNode n = node_at(d, k);
                if (n.kind == SCM_SYMBOL)
                    arena_push(&d->arena, &parts, n.name);
                else if (n.kind == SCM_NUMBER && parts.len == 1 && sv_eq_cstr(parts.items[0], "srfi"))
                    arena_push(&d->arena, &parts, indexed_concat(&d->arena, SV_LIT("srfi-"), n.text));
                else if (n.kind == SCM_LIST || n.kind == SCM_NUMBER)
                    continue;
                else
                    return SV_LIT("");
            }
        }
    }
    Str key = {0};
    for (size_t j = 0; j < parts.len; j++) {
        if (key.len) str_push(&key, ' ');
        str_append(&key, parts.items[j]);
    }
    return indexed_take(&d->arena, &key);
}

static void import_module(IndexedDocument *d, const StrView key) {
    if ((!key.len)) {
        d->unknown_imports = true;
        return;
    }
    if (!known_module(key)) {
        d->unknown_imports = true;
        if (!scheme_has(d->other_modules, key)) arena_push(&d->arena, &d->other_modules, key);
        return;
    }
    if (!scheme_has(d->modules, key)) arena_push(&d->arena, &d->modules, key);
}

// A Guile use-modules spec: (a b) or ((a b) #:select (...) #:prefix p: ...).
static void use_module_spec(IndexedDocument *d, int spec) {
    if (!is_list(d, spec) || (!node_at(d, spec).kids.len)) return;
    const int first = node_at(d, spec).kids.items[0];
    if (is_list(d, first)) {
        bool renamed = false;
        for (size_t k = 1; k < nkids(d, spec); k++)
            if (is_keyword(d, kid(d, spec, k), "prefix") || is_keyword(d, kid(d, spec, k), "renamer")) renamed = true;
        if (!renamed) import_module(d, module_key(d, first));
        return;
    }
    import_module(d, module_key(d, spec));
}

// An R7RS / R6RS import set: (scheme base), (only SET id...), (prefix SET p), ...
static void import_set(IndexedDocument *d, int set) {
    if (!is_list(d, set) || (!node_at(d, set).kids.len)) {
        d->unknown_imports = true; // Chez's (import module-name)
        return;
    }
    const StrView h = head_name(d, set);
    if ((sv_eq_cstr(h, "only") || sv_eq_cstr(h, "except")) && nkids(d, set) >= 2 && is_list(d, kid(d, set, 1))) {
        import_set(d, kid(d, set, 1));
        return;
    }
    if ((sv_eq_cstr(h, "prefix") || sv_eq_cstr(h, "rename")) && nkids(d, set) >= 2 && is_list(d, kid(d, set, 1))) {
        if (sv_eq_cstr(h, "rename")) d->unknown_imports = true;
        return;
    }
    if (sv_eq_cstr(h, "for") && nkids(d, set) >= 2) { // R6RS (for SET phase...)
        import_set(d, kid(d, set, 1));
        return;
    }
    import_module(d, module_key(d, set));
}

static void scan_imports(IndexedDocument *d, const SchemeIndices forms) {
    {
        SchemeIndices indices = forms;
        for (size_t idx = 0; idx < indices.len; idx++) {
            int f = indices.items[idx];
            {
                const StrView h = head_name(d, f);
                if ((!h.len)) continue;
                if (sv_eq_cstr(h, "define-module") || sv_eq_cstr(h, "use-modules") || sv_eq_cstr(h, "import") ||
                    sv_eq_cstr(h, "define-library") || sv_eq_cstr(h, "library"))
                    d->declares_imports = true;
                if (sv_eq_cstr(h, "define-module")) {
                    if (!is_list(d, kid(d, f, 1))) d->unknown_imports = true; // Gauche's (define-module name ...)
                    for (size_t k = 2; k + 1 < nkids(d, f); k++) {
                        const int kw = kid(d, f, k);
                        if (is_keyword(d, kw, "use-module") || is_keyword(d, kw, "autoload")) {
                            if (is_keyword(d, kw, "use-module"))
                                use_module_spec(d, kid(d, f, k + 1));
                            else
                                import_module(d, module_key(d, kid(d, f, k + 1)));
                        } else if (is_keyword(d, kw, "export") || is_keyword(d, kw, "export-syntax") ||
                                   is_keyword(d, kw, "replace") || is_keyword(d, kw, "re-export") ||
                                   is_keyword(d, kw, "export!")) {
                            export_list(d, kid(d, f, k + 1), 0);
                        } else if (is_keyword(d, kw, "pure")) {
                            d->guile_visible = false;
                        }
                    }
                    for (size_t k = 2; k < nkids(d, f); k++)
                        if (is_keyword(d, kid(d, f, k), "pure")) d->guile_visible = false;
                } else if (sv_eq_cstr(h, "use-modules")) {
                    for (size_t k = 1; k < nkids(d, f); k++)
                        use_module_spec(d, kid(d, f, k));
                } else if (sv_eq_cstr(h, "import")) {
                    for (size_t k = 1; k < nkids(d, f); k++)
                        import_set(d, kid(d, f, k));
                } else if (sv_eq_cstr(h, "define-library") || sv_eq_cstr(h, "library")) {
                    d->guile_visible = false;
                    library_decls(d, f, 2, true);
                } else if (sv_eq_cstr(h, "begin") || sv_eq_cstr(h, "eval-when") || sv_eq_cstr(h, "cond-expand")) {
                    SchemeIndices inner = {0};
                    for (size_t k = 1; k < nkids(d, f); k++) {
                        if (sv_eq_cstr(h, "cond-expand")) {
                            if (is_list(d, kid(d, f, k)))
                                for (size_t j = 1; j < nkids(d, kid(d, f, k)); j++)
                                    arena_push(&d->arena, &inner, kid(d, kid(d, f, k), j));
                        } else {
                            arena_push(&d->arena, &inner, kid(d, f, k));
                        }
                    }
                    scan_imports(d, inner);
                } else if (sv_eq_cstr(h, "select-module") || sv_eq_cstr(h, "use") || sv_eq_cstr(h, "require") ||
                           sv_eq_cstr(h, "require-extension")) {
                    d->unknown_imports = true;
                }
            }
        }
    }
}

static void library_decls(IndexedDocument *d, int lib, size_t from, bool imports) {
    for (size_t k = from; k < nkids(d, lib); k++) {
        const int decl = kid(d, lib, k);
        const StrView h = head_name(d, decl);
        if (sv_eq_cstr(h, "import") && imports) {
            for (size_t j = 1; j < nkids(d, decl); j++)
                import_set(d, kid(d, decl, j));
        } else if (sv_eq_cstr(h, "export") && imports) {
            export_list(d, decl, 1);
        } else if (sv_eq_cstr(h, "cond-expand")) {
            for (size_t j = 1; j < nkids(d, decl); j++)
                if (is_list(d, kid(d, decl, j))) library_decls(d, kid(d, decl, j), 1, imports);
        } else if (sv_eq_cstr(h, "include-library-declarations")) {
            d->unknown_imports = true;
        }
    }
}

static void export_list(IndexedDocument *d, int list, size_t from) {
    if (!is_list(d, list)) return;
    for (size_t k = from; k < nkids(d, list); k++) {
        const int x = kid(d, list, k);
        if (is_sym(d, x)) {
            arena_push(&d->arena, &d->export_nodes, x);
        } else if (is_list(d, x) && nkids(d, x) >= 2) {
            // (rename a b) in R7RS/R6RS, (a . b) in Guile.
            const int first = kid(d, x, 0);
            if (is_sym(d, first) && sv_eq_cstr(node_at(d, first).name, "rename") && is_sym(d, kid(d, x, 1)))
                arena_push(&d->arena, &d->export_nodes, kid(d, x, 1));
            else if (is_sym(d, first))
                arena_push(&d->arena, &d->export_nodes, first);
        }
    }
}

// --- Definitions ---

static DefTarget target(IndexedDocument *d, int form) {
    DefTarget t = {.name = -1, .formals = -1};
    int x = kid(d, form, 1);
    if (is_sym(d, x)) {
        t.name = x;
        return t;
    }
    SchemeIndices chain = {0};
    while (is_list(d, x) && !(!node_at(d, x).kids.len)) {
        arena_push(&d->arena, &chain, x);
        x = node_at(d, x).kids.items[0];
    }
    if (!is_sym(d, x)) return t;
    t.name = x;
    t.formals = chain.items[chain.len - 1];
    chain.len--;
    t.outer = chain;
    return t;
}

static bool is_define(const StrView h) {
    return sv_eq_cstr(h, "define") || sv_eq_cstr(h, "define-public") || sv_eq_cstr(h, "define*") ||
           sv_eq_cstr(h, "define*-public") || sv_eq_cstr(h, "define-inlinable") || sv_eq_cstr(h, "define-integrable") ||
           sv_eq_cstr(h, "define-once") || sv_eq_cstr(h, "define-constant");
}
static bool is_macro_define(const StrView h) {
    return sv_eq_cstr(h, "define-syntax") || sv_eq_cstr(h, "define-syntax-rule") || sv_eq_cstr(h, "define-macro") ||
           sv_eq_cstr(h, "defmacro") || sv_eq_cstr(h, "define-syntax-parameter") || sv_eq_cstr(h, "define-macro*");
}
static bool is_lambda(const StrView h) {
    return sv_eq_cstr(h, "lambda") || sv_eq_cstr(h, "lambda*") || sv_eq_cstr(h, "\xce\xbb");
}

// The arity and argument list of the value a define binds, when it is a lambda.
static void value_shape(IndexedDocument *d, int value, Binding *b) {
    const StrView h = head_name(d, value);
    if (is_lambda(h) && nkids(d, value) >= 2) {
        const FormalsInfo fi = formals(d, kid(d, value, 1), 0, false);
        b->arity = fi.arity;
        b->kind = b->kind == BK_GLOBAL ? BK_FUNCTION : b->kind;
        const StrView ft = is_sym(d, kid(d, value, 1))
                               ? indexed_concat(&d->arena, SV_LIT(". "), node_at(d, kid(d, value, 1)).name)
                               : text(d, node_at(d, kid(d, value, 1)).range);
        if (is_sym(d, kid(d, value, 1)))
            b->sig = indexed_concat(&d->arena, SV_LIT("("), b->name, SV_LIT(" "), ft, SV_LIT(")"));
        else
            b->sig = indexed_concat(
                &d->arena, SV_LIT("("), b->name,
                (ft.len > 2 ? indexed_concat(&d->arena, SV_LIT(" "), sv_sub(ft, 1, SV_NPOS)) : SV_LIT(")")));
    } else if ((sv_eq_cstr(h, "case-lambda") || sv_eq_cstr(h, "case-lambda*")) && nkids(d, value) >= 2) {
        b->arity.known = true;
        b->kind = b->kind == BK_GLOBAL ? BK_FUNCTION : b->kind;
        for (size_t k = 1; k < nkids(d, value); k++) {
            const int clause = kid(d, value, k);
            if (!is_list(d, clause) || nkids(d, clause) == 0) {
                b->arity.known = false;
                continue;
            }
            const FormalsInfo fi = formals(d, kid(d, clause, 0), 0, false);
            if (!fi.arity.known) b->arity.known = false;
            for (size_t ci = 0; ci < fi.arity.clauses.len; ci++)
                arena_push(&d->arena, &b->arity.clauses, fi.arity.clauses.items[ci]);
        }
    }
}

static void declare_binding(IndexedDocument *d, int name, int form, int scope, BK kind, const StrView origin,
                            SchemeIndices *body_names) {
    if (!is_sym(d, name)) return;
    if (scope == 0 || d->in_cond_expand > 0) {
        int prev = -1;
        {
            SchemeIndices indices = d->scopes.items[(size_t)scope].bindings;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (sv_eq(d->bindings.items[(size_t)b].name, node_at(d, name).name)) prev = b;
            }
        }
        if (prev >= 0) {
            Binding *b = &d->bindings.items[(size_t)prev];
            b->def_count++;
            d->def_binding[name] = prev;
            add_occ(d, name, prev, true);
            return;
        }
    }
    const int id = bind(d, name, scope, kind, node_at(d, form).range, origin);
    if (body_names) arena_push(&d->arena, body_names, name);
    (void)id;
}

// Creates the bindings a body form introduces, before the body is walked
// (a body's definitions are visible throughout it).
static void declare(IndexedDocument *d, int form, int scope, bool top, SchemeIndices *body_names) {
    const StrView h = head_name(d, form);
    if ((!h.len)) return;
    if (!top && lookup(d, scope, h) >= 0 && d->bindings.items[(size_t)(lookup(d, scope, h))].scope != 0) return;
    const BK var = top ? BK_GLOBAL : BK_INTERNAL;
    if (sv_eq_cstr(h, "begin")) {
        for (size_t k = 1; k < nkids(d, form); k++)
            declare(d, kid(d, form, k), scope, top, body_names);
    } else if (sv_eq_cstr(h, "eval-when")) {
        for (size_t k = 2; k < nkids(d, form); k++)
            declare(d, kid(d, form, k), scope, top, body_names);
    } else if (sv_eq_cstr(h, "cond-expand")) {
        // Only one clause is ever expanded: they may define the same names.
        d->in_cond_expand++;
        for (size_t k = 1; k < nkids(d, form); k++)
            if (is_list(d, kid(d, form, k)))
                for (size_t j = 1; j < nkids(d, kid(d, form, k)); j++)
                    declare(d, kid(d, kid(d, form, k), j), scope, top, NULL);
        d->in_cond_expand--;
    } else if (sv_eq_cstr(h, "define-library") || sv_eq_cstr(h, "library")) {
        for (size_t k = 2; k < nkids(d, form); k++) {
            const int decl = kid(d, form, k);
            if (sv_eq_cstr(h, "library")) {
                const StrView dh = head_name(d, decl);
                if (!sv_eq_cstr(dh, "export") && !sv_eq_cstr(dh, "import")) declare(d, decl, scope, top, body_names);
            } else if (sv_eq_cstr(head_name(d, decl), "begin")) {
                declare(d, decl, scope, top, body_names);
            }
        }
    } else if (is_define(h)) {
        const DefTarget t = target(d, form);
        if (t.name < 0) return;
        const bool proc = t.formals >= 0;
        declare_binding(d, t.name, form, scope, proc ? (top ? BK_FUNCTION : BK_INTERNAL) : var,
                        top ? SV_LIT("") : SV_LIT("internal definition"), body_names);
        int def_id = d->def_binding[t.name];
        if (def_id < 0) return;
        Binding *b = &d->bindings.items[(size_t)def_id];
        if (b->node != t.name) return;
        if (proc) {
            const FormalsInfo fi = formals(d, t.formals, 1, false);
            b->arity = fi.arity;
            b->sig = text(d, node_at(d, t.formals).range);
            // A docstring: a string first in a body that has more after it.
            if (nkids(d, form) >= 4 && node_at(d, kid(d, form, 2)).kind == SCM_STRING)
                b->doc = scheme_string_value(d, node_at(d, kid(d, form, 2)).text);
        } else {
            value_shape(d, kid(d, form, 2), b);
            const int value = kid(d, form, 2);
            if (is_lambda(head_name(d, value)) && nkids(d, value) >= 4 &&
                node_at(d, kid(d, value, 2)).kind == SCM_STRING)
                b->doc = scheme_string_value(d, node_at(d, kid(d, value, 2)).text);
        }
    } else if (is_macro_define(h)) {
        int name = kid(d, form, 1);
        if (is_list(d, name) && nkids(d, name) > 0) name = kid(d, name, 0);
        declare_binding(d, name, form, scope, BK_MACRO, SV_LIT("macro"), NULL);
        // (define-syntax-rule (name args) "doc" template)
        int def_id = name < 0 ? -1 : d->def_binding[name];
        if (sv_eq_cstr(h, "define-syntax-rule") && def_id >= 0 && nkids(d, form) >= 4 &&
            node_at(d, kid(d, form, 2)).kind == SCM_STRING) {
            Binding *b = &d->bindings.items[(size_t)def_id];
            if (b->node == name) {
                b->doc = scheme_string_value(d, node_at(d, kid(d, form, 2)).text);
                if (is_list(d, kid(d, form, 1))) b->sig = text(d, node_at(d, kid(d, form, 1)).range);
            }
        }
    } else if (sv_eq_cstr(h, "define-values")) {
        const FormalsInfo fi = formals(d, kid(d, form, 1), 0, false);
        {
            SchemeIndices indices = fi.names;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int n = indices.items[idx];
                declare_binding(d, n, form, scope, top ? BK_GLOBAL : BK_DESTRUCTURED, SV_LIT("define-values"), NULL);
            }
        }
    } else if (sv_eq_cstr(h, "define-record-type*")) {
        declare_guix_record(d, form, scope);
    } else if (sv_eq_cstr(h, "define-record-type")) {
        declare_record(d, form, scope);
    } else if (sv_eq_cstr(h, "define-condition-type")) {
        // (define-condition-type name super pred (field accessor)...)
        declare_binding(d, kid(d, form, 1), form, scope, BK_RECORD, SV_LIT("condition type"), NULL);
        declare_fn(d, kid(d, form, 3), form, scope, 1, 1, SV_LIT("record"));
        for (size_t k = 4; k < nkids(d, form); k++)
            if (is_list(d, kid(d, form, k)))
                declare_fn(d, kid(d, kid(d, form, k), 1), form, scope, 1, 1, SV_LIT("record"));
    } else if (sv_eq_cstr(h, "define-class")) {
        declare_binding(d, kid(d, form, 1), form, scope, BK_RECORD, SV_LIT("class"), NULL);
        document_from_comments(d, kid(d, form, 1), form);
        for (size_t k = 3; k < nkids(d, form); k++) {
            const int slot = kid(d, form, k);
            if (!is_list(d, slot)) continue;
            for (size_t j = 1; j + 1 < nkids(d, slot); j++)
                if (is_keyword(d, kid(d, slot, j), "accessor") || is_keyword(d, kid(d, slot, j), "getter") ||
                    is_keyword(d, kid(d, slot, j), "setter"))
                    declare_binding(d, kid(d, slot, j + 1), form, scope, BK_GLOBAL, SV_LIT("slot accessor"), NULL);
        }
    } else if (sv_eq_cstr(h, "define-generic") || sv_eq_cstr(h, "define-accessor")) {
        declare_binding(d, kid(d, form, 1), form, scope, BK_GLOBAL, SV_LIT("generic"), NULL);
        document_from_comments(d, kid(d, form, 1), form);
    } else if (sv_eq_cstr(h, "define-method")) {
        int head = kid(d, form, 1);
        if (is_list(d, head) && nkids(d, head) > 0) {
            int name = kid(d, head, 0);
            if (is_list(d, name) && sv_eq_cstr(head_name(d, name), "setter")) name = kid(d, name, 1);
            if (is_sym(d, name)) {
                const int prev = lookup(d, scope, node_at(d, name).name);
                if (prev >= 0)
                    add_occ(d, name, prev, true);
                else
                    declare_binding(d, name, form, scope, BK_GLOBAL, SV_LIT("generic"), NULL);
                if (prev >= 0) d->bindings.items[(size_t)prev].arity.known = false;
            }
        }
    }
}

// The comments above a define-class / define-generic document the name it defines
// (unless an earlier definition of the name already has documentation).
static void document_from_comments(IndexedDocument *d, int name, int form) {
    if (!is_sym(d, name)) return;
    int def_id = name < 0 ? -1 : d->def_binding[name];
    if (def_id < 0) return;
    Binding *b = &d->bindings.items[(size_t)def_id];
    if ((!b->doc.len)) b->doc = leading_comment(d, form);
}

static void declare_fn(IndexedDocument *d, int name, int form, int scope, int min, int max, const StrView origin) {
    if (!is_sym(d, name)) return;
    const bool fresh = lookup(d, scope, node_at(d, name).name) < 0 || scope != 0;
    declare_binding(d, name, form, scope, BK_FUNCTION, origin, NULL);
    if (!fresh) return;
    Binding *b = &d->bindings.items[d->bindings.len - 1];
    if (b->node != name) return;
    if (min >= 0) {
        b->arity.known = true;
        arena_push(&d->arena, &b->arity.clauses, ((Clause){min, max}));
    }
}

// Guix's (define-record-type* <type> syntax-ctor ctor pred [#:option x]... (field accessor option...)...)
static void declare_guix_record(IndexedDocument *d, int form, int scope) {
    declare_binding(d, kid(d, form, 1), form, scope, BK_RECORD, SV_LIT("record type"), NULL);
    declare_binding(d, kid(d, form, 2), form, scope, BK_MACRO, SV_LIT("record syntax"), NULL);
    declare_fn(d, kid(d, form, 3), form, scope, -1, -1, SV_LIT("record constructor"));
    declare_fn(d, kid(d, form, 4), form, scope, 1, 1, SV_LIT("record predicate"));
    for (size_t k = 5; k < nkids(d, form); k++) {
        const int x = kid(d, form, k);
        if (node_at(d, x).kind == SCM_KEYWORD) {
            if (is_sym(d, kid(d, form, k + 1)))
                declare_binding(d, kid(d, form, k + 1), form, scope, BK_MACRO, SV_LIT("record option"), NULL);
            k++;
            continue;
        }
        if (is_list(d, x)) declare_fn(d, kid(d, x, 1), form, scope, 1, 1, SV_LIT("record accessor"));
    }
}

static void declare_record(IndexedDocument *d, int form, int scope) {
    const int spec = kid(d, form, 1);
    const int second = kid(d, form, 2);
    static const char *const kR6Clauses[] = {"fields", "parent",        "protocol",  "sealed",
                                             "opaque", "nongenerative", "parent-rtd"};
    const bool r6 = second < 0 || (is_list(d, second) && has_word(kR6Clauses, sizeof(kR6Clauses) / sizeof(*kR6Clauses),
                                                                  head_name(d, second)));
    if (r6) {
        // (define-record-type name clause...) or ((name ctor pred) clause...).
        StrView base = {0};
        if (is_sym(d, spec)) {
            base = node_at(d, spec).name;
            declare_binding(d, spec, form, scope, BK_RECORD, SV_LIT("record type"), NULL);
        } else if (is_list(d, spec) && nkids(d, spec) >= 1) {
            if (is_sym(d, kid(d, spec, 0))) base = node_at(d, kid(d, spec, 0)).name;
            declare_binding(d, kid(d, spec, 0), form, scope, BK_RECORD, SV_LIT("record type"), NULL);
            declare_fn(d, kid(d, spec, 1), form, scope, -1, -1, SV_LIT("record"));
            declare_fn(d, kid(d, spec, 2), form, scope, 1, 1, SV_LIT("record"));
        }
        for (size_t k = 2; k < nkids(d, form); k++) {
            const int clause = kid(d, form, k);
            if (!sv_eq_cstr(head_name(d, clause), "fields")) continue;
            for (size_t j = 1; j < nkids(d, clause); j++) {
                const int f = kid(d, clause, j);
                if (!is_list(d, f)) continue;
                const StrView mut = head_name(d, f);
                if (sv_eq_cstr(mut, "immutable") || sv_eq_cstr(mut, "mutable")) {
                    declare_fn(d, kid(d, f, 2), form, scope, 1, 1, SV_LIT("record"));
                    if (sv_eq_cstr(mut, "mutable")) declare_fn(d, kid(d, f, 3), form, scope, 2, 2, SV_LIT("record"));
                }
            }
        }
        (void)base;
        return;
    }
    // SRFI 9 / R7RS: (define-record-type <name> (ctor field...) pred (field accessor [modifier])...)
    int type = spec;
    if (is_list(d, spec) && nkids(d, spec) > 0) type = kid(d, spec, 0); // Guile: (<name> #:opaque? ...)
    declare_binding(d, type, form, scope, BK_RECORD, SV_LIT("record type"), NULL);
    if (is_list(d, second) && nkids(d, second) > 0) {
        const int n = (int)(nkids(d, second)) - 1;
        declare_fn(d, kid(d, second, 0), form, scope, n, n, SV_LIT("record constructor"));
    } else if (is_sym(d, second)) {
        declare_fn(d, second, form, scope, -1, -1, SV_LIT("record constructor"));
    }
    declare_fn(d, kid(d, form, 3), form, scope, 1, 1, SV_LIT("record predicate"));
    for (size_t k = 4; k < nkids(d, form); k++) {
        const int f = kid(d, form, k);
        if (!is_list(d, f)) continue;
        declare_fn(d, kid(d, f, 1), form, scope, 1, 1, SV_LIT("record accessor"));
        declare_fn(d, kid(d, f, 2), form, scope, 2, 2, SV_LIT("record modifier"));
    }
}

// --- Walking ---

static void walk_body(IndexedDocument *d, const SchemeIndices forms, size_t from, int scope, bool top) {
    SchemeIndices names = {0};
    for (size_t k = from; k < forms.len; k++)
        declare(d, forms.items[k], scope, top, top ? NULL : &names);
    if (!top) duplicates(d, names, SV_LIT("body"), SV_LIT("duplicate definition"));
    for (size_t k = from; k < forms.len; k++)
        walk(d, forms.items[k], scope, MODE_CODE);
}

static void walk_kids(IndexedDocument *d, int n, size_t from, int scope, Mode m) {
    for (size_t k = from; k < nkids(d, n); k++)
        walk(d, kid(d, n, k), scope, m);
}

static void walk(IndexedDocument *d, int n, int scope, Mode m) {
    if (n < 0) return;
    const SchemeNode x = node_at(d, n);
    switch (x.kind) {
        case SCM_SYMBOL:
            if (!sv_eq_cstr(x.name, "...") && !sv_eq_cstr(x.name, "_")) ref(d, n, scope, false);
            return;
        case SCM_LIST:
            if (m == MODE_TEMPLATE)
                walk_kids(d, n, 0, scope, m);
            else
                walk_form(d, n, scope);
            return;
        case SCM_VECTOR:
            if (m == MODE_TEMPLATE) walk_kids(d, n, 0, scope, m);
            return;
        case SCM_PREFIX: walk_prefix(d, n, scope, m); return;
        default: return;
    }
}

static void walk_prefix(IndexedDocument *d, int n, int scope, Mode m) {
    const SchemeNode x = node_at(d, n);
    const int operand = (!x.kids.len) ? -1 : x.kids.items[0];
    const StrView p = x.text;
    if (m == MODE_TEMPLATE) {
        if (sv_eq_cstr(p, "#,") || sv_eq_cstr(p, "#,@"))
            walk(d, operand, scope, MODE_CODE);
        else
            walk(d, operand, scope, MODE_TEMPLATE);
        return;
    }
    if (sv_eq_cstr(p, "'")) return;
    if (sv_eq_cstr(p, "`"))
        quasi(d, operand, scope, 1, false);
    else if (sv_eq_cstr(p, "#~"))
        quasi(d, operand, scope, 1, true);
    else if (sv_eq_cstr(p, "#'") || sv_eq_cstr(p, "#`"))
        walk(d, operand, scope, MODE_TEMPLATE);
    else
        walk(d, operand, scope, MODE_CODE); // , ,@ #$ ... outside a template
}

// A quasiquote (or Guix gexp) template: only the unquoted parts are code.
static void quasi(IndexedDocument *d, int n, int scope, int depth, bool gexp) {
    if (n < 0) return;
    const SchemeNode x = node_at(d, n);
    if (x.kind == SCM_PREFIX) {
        const int operand = (!x.kids.len) ? -1 : x.kids.items[0];
        const StrView p = x.text;
        const bool up = gexp ? sv_eq_cstr(p, "#~") : sv_eq_cstr(p, "`");
        const bool down =
            gexp ? (sv_eq_cstr(p, "#$") || sv_eq_cstr(p, "#$@") || sv_eq_cstr(p, "#+") || sv_eq_cstr(p, "#+@"))
                 : (sv_eq_cstr(p, ",") || sv_eq_cstr(p, ",@"));
        if (down && depth == 1)
            walk(d, operand, scope, MODE_CODE);
        else
            quasi(d, operand, scope, depth + (up ? 1 : down ? -1 : 0), gexp);
        return;
    }
    if (x.kind == SCM_LIST || x.kind == SCM_VECTOR) {
        const StrView h = x.kind == SCM_LIST ? head_name(d, n) : SV_LIT("");
        if (x.kind == SCM_LIST && x.kids.len == 2) {
            const bool down = gexp ? (sv_eq_cstr(h, "ungexp") || sv_eq_cstr(h, "ungexp-splicing") ||
                                      sv_eq_cstr(h, "ungexp-native") || sv_eq_cstr(h, "ungexp-native-splicing"))
                                   : (sv_eq_cstr(h, "unquote") || sv_eq_cstr(h, "unquote-splicing"));
            const bool up = gexp ? sv_eq_cstr(h, "gexp") : sv_eq_cstr(h, "quasiquote");
            if (down && depth == 1) {
                walk(d, x.kids.items[1], scope, MODE_CODE);
                return;
            }
            if (up || down) {
                quasi(d, x.kids.items[1], scope, depth + (up ? 1 : -1), gexp);
                return;
            }
        }
        {
            SchemeIndices indices = x.kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int k = indices.items[idx];
                quasi(d, k, scope, depth, gexp);
            }
        }
    }
}

// A pattern variable binder for syntax-rules / syntax-case / with-syntax.
static void syntax_pattern(IndexedDocument *d, int n, int scope, const IndexedStrings literals, const StrView ellipsis,
                           SchemeIndices *bound) {
    if (n < 0) return;
    const SchemeNode x = node_at(d, n);
    if (x.kind == SCM_SYMBOL) {
        if (sv_eq_cstr(x.name, "_") || sv_eq(x.name, ellipsis) || scheme_has(literals, x.name)) return;
        {
            SchemeIndices indices = (*bound);
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (sv_eq(node_at(d, b).name, x.name)) return;
            }
        }
        arena_push(&d->arena, bound, n);
        bind(d, n, scope, BK_PATTERN, x.range, SV_LIT("pattern variable"));
    } else if (x.kind == SCM_LIST || x.kind == SCM_VECTOR) {
        {
            SchemeIndices indices = x.kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int k = indices.items[idx];
                syntax_pattern(d, k, scope, literals, ellipsis, bound);
            }
        }
    } else if (x.kind == SCM_PREFIX && !(!x.kids.len)) {
        syntax_pattern(d, x.kids.items[0], scope, literals, ellipsis, bound);
    }
}

static IndexedStrings literals(IndexedDocument *d, int list) {
    IndexedStrings out = {0};
    if (is_list(d, list)) {
        SchemeIndices indices = node_at(d, list).kids;
        for (size_t idx = 0; idx < indices.len; idx++) {
            int k = indices.items[idx];
            if (is_sym(d, k)) add_name(&d->arena, &out, node_at(d, k).name);
        }
    }
    return out;
}

static void syntax_rules(IndexedDocument *d, int form, int scope) {
    size_t at = 1;
    StrView ellipsis = SV_LIT("...");
    if (is_sym(d, kid(d, form, 1))) {
        ellipsis = node_at(d, kid(d, form, 1)).name;
        at = 2;
    }
    const IndexedStrings lits = literals(d, kid(d, form, at));
    for (size_t k = at + 1; k < nkids(d, form); k++) {
        const int clause = kid(d, form, k);
        if (!is_list(d, clause) || nkids(d, clause) < 1) continue;
        const int s = new_scope(d, scope, node_at(d, clause).range);
        SchemeIndices bound = {0};
        const int pat = kid(d, clause, 0);
        if (is_list(d, pat)) {
            for (size_t j = 1; j < nkids(d, pat); j++)
                syntax_pattern(d, kid(d, pat, j), s, lits, ellipsis, &bound);
        }
        walk_kids(d, clause, 1, s, MODE_TEMPLATE);
    }
}

static void syntax_case(IndexedDocument *d, int form, int scope) {
    walk(d, kid(d, form, 1), scope, MODE_CODE);
    size_t at = 2;
    StrView ellipsis = SV_LIT("...");
    if (is_sym(d, kid(d, form, 2)) && nkids(d, form) > 3 && is_list(d, kid(d, form, 3)) &&
        !is_list(d, kid(d, kid(d, form, 3), 0))) {
        ellipsis = node_at(d, kid(d, form, 2)).name;
        at = 3;
    }
    const IndexedStrings lits = literals(d, kid(d, form, at));
    for (size_t k = at + 1; k < nkids(d, form); k++) {
        const int clause = kid(d, form, k);
        if (!is_list(d, clause) || nkids(d, clause) < 1) continue;
        const int s = new_scope(d, scope, node_at(d, clause).range);
        SchemeIndices bound = {0};
        syntax_pattern(d, kid(d, clause, 0), s, lits, ellipsis, &bound);
        walk_kids(d, clause, 1, s, MODE_CODE);
    }
}

// ice-9 match patterns.
static void match_pattern(IndexedDocument *d, int n, int scope, SchemeIndices *bound) {
    if (n < 0) return;
    const SchemeNode x = node_at(d, n);
    if (x.kind == SCM_SYMBOL) {
        const StrView nm = x.name;
        if (sv_eq_cstr(nm, "_") || sv_eq_cstr(nm, "...") || sv_eq_cstr(nm, "___") || sv_starts_with(nm, SV_LIT("..")) ||
            sv_starts_with(nm, SV_LIT("__")))
            return;
        {
            SchemeIndices indices = (*bound);
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (sv_eq(node_at(d, b).name, nm)) {
                    ref(d, n, scope, false);
                    return;
                }
            }
        }
        arena_push(&d->arena, bound, n);
        bind(d, n, scope, BK_PATTERN, x.range, SV_LIT("pattern variable"));
        return;
    }
    if (x.kind == SCM_PREFIX) {
        if (sv_eq_cstr(x.text, "`") && !(!x.kids.len)) match_quasi(d, x.kids.items[0], scope, bound);
        return; // 'datum
    }
    if (x.kind == SCM_VECTOR) {
        {
            SchemeIndices indices = x.kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int k = indices.items[idx];
                match_pattern(d, k, scope, bound);
            }
        }
        return;
    }
    if (x.kind != SCM_LIST || (!x.kids.len)) return;
    const StrView h = head_name(d, n);
    if (sv_eq_cstr(h, "quote")) return;
    if (sv_eq_cstr(h, "quasiquote")) {
        match_quasi(d, kid(d, n, 1), scope, bound);
    } else if (sv_eq_cstr(h, "?")) {
        walk(d, kid(d, n, 1), scope, MODE_CODE);
        for (size_t k = 2; k < x.kids.len; k++)
            match_pattern(d, x.kids.items[k], scope, bound);
    } else if (sv_eq_cstr(h, "=")) {
        walk(d, kid(d, n, 1), scope, MODE_CODE);
        for (size_t k = 2; k < x.kids.len; k++)
            match_pattern(d, x.kids.items[k], scope, bound);
    } else if (sv_eq_cstr(h, "$") || sv_eq_cstr(h, "struct") || sv_eq_cstr(h, "object")) {
        if (is_sym(d, kid(d, n, 1))) ref(d, kid(d, n, 1), scope, false);
        for (size_t k = 2; k < x.kids.len; k++)
            match_pattern(d, x.kids.items[k], scope, bound);
    } else if (sv_eq_cstr(h, "and") || sv_eq_cstr(h, "or") || sv_eq_cstr(h, "not")) {
        for (size_t k = 1; k < x.kids.len; k++)
            match_pattern(d, x.kids.items[k], scope, bound);
    } else if (sv_eq_cstr(h, "set!") || sv_eq_cstr(h, "get!")) {
        match_pattern(d, kid(d, n, 1), scope, bound);
    } else {
        {
            SchemeIndices indices = x.kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int k = indices.items[idx];
                match_pattern(d, k, scope, bound);
            }
        }
    }
}

static void match_quasi(IndexedDocument *d, int n, int scope, SchemeIndices *bound) {
    if (n < 0) return;
    const SchemeNode x = node_at(d, n);
    if (x.kind == SCM_PREFIX) {
        if ((sv_eq_cstr(x.text, ",") || sv_eq_cstr(x.text, ",@")) && !(!x.kids.len))
            match_pattern(d, x.kids.items[0], scope, bound);
        return;
    }
    if (x.kind == SCM_LIST || x.kind == SCM_VECTOR) {
        const StrView h = head_name(d, n);
        if ((sv_eq_cstr(h, "unquote") || sv_eq_cstr(h, "unquote-splicing")) && x.kids.len == 2) {
            match_pattern(d, x.kids.items[1], scope, bound);
            return;
        }
        {
            SchemeIndices indices = x.kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int k = indices.items[idx];
                match_quasi(d, k, scope, bound);
            }
        }
    }
}

static void match_clause(IndexedDocument *d, int clause, int scope) {
    if (!is_list(d, clause) || nkids(d, clause) == 0) return;
    const int s = new_scope(d, scope, node_at(d, clause).range);
    SchemeIndices bound = {0};
    match_pattern(d, kid(d, clause, 0), s, &bound);
    size_t from = 1;
    const int esc = kid(d, clause, 1);
    if (is_list(d, esc) && sv_eq_cstr(head_name(d, esc), "=>") && is_sym(d, kid(d, esc, 1))) {
        bind(d, kid(d, esc, 1), s, BK_PATTERN, node_at(d, esc).range, SV_LIT("match failure continuation"));
        from = 2;
    }
    walk_body(d, node_at(d, clause).kids, from, s, false);
}

static void lambda(IndexedDocument *d, int form, size_t formals_at, int scope, const StrView origin, StrView what) {
    const int s = new_scope(d, scope, node_at(d, form).range);
    bind_formals(d, kid(d, form, formals_at), 0, s, BK_PARAM, origin, false, what);
    walk_body(d, node_at(d, form).kids, formals_at + 1, s, false);
}

// let / letrec / letrec* / let* / named let / do.
static void let(IndexedDocument *d, int form, int scope, const StrView h) {
    size_t at = 1;
    int loop_scope = scope;
    if (sv_eq_cstr(h, "let") && is_sym(d, kid(d, form, 1))) {
        loop_scope = new_scope(d, scope, node_at(d, form).range);
        bind(d, kid(d, form, 1), loop_scope, BK_LOOP_NAME, node_at(d, form).range, SV_LIT("named let"));
        Binding *lb = &d->bindings.items[d->bindings.len - 1];
        lb->arity.known = true;
        const int n = is_list(d, kid(d, form, 2)) ? (int)(nkids(d, kid(d, form, 2))) : 0;
        arena_push(&d->arena, &lb->arity.clauses, ((Clause){n, n}));
        StrView sig = indexed_concat(&d->arena, SV_LIT("("), lb->name);
        if (is_list(d, kid(d, form, 2))) {
            SchemeIndices indices = node_at(d, kid(d, form, 2)).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (is_list(d, b) && is_sym(d, kid(d, b, 0)))
                    sig = indexed_concat(&d->arena, sig, SV_LIT(" "), node_at(d, kid(d, b, 0)).name);
            }
        }
        lb->sig = indexed_concat(&d->arena, sig, SV_LIT(")"));
        at = 2;
    }
    const int bindings = kid(d, form, at);
    const bool rec = sv_eq_cstr(h, "letrec") || sv_eq_cstr(h, "letrec*");
    const bool seq = sv_eq_cstr(h, "let*") || sv_eq_cstr(h, "and-let*");
    const int s = new_scope(d, loop_scope, node_at(d, form).range);
    const BK kind = loop_scope != scope ? BK_PARAM : BK_LEXICAL;
    const StrView origin =
        loop_scope != scope ? indexed_concat(&d->arena, SV_LIT("named let "), node_at(d, kid(d, form, 1)).name) : h;
    SchemeIndices names = {0};
    if (is_list(d, bindings)) {
        if (rec) {
            SchemeIndices indices = node_at(d, bindings).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (is_list(d, b) && is_sym(d, kid(d, b, 0))) {
                    arena_push(&d->arena, &names, kid(d, b, 0));
                    bind(d, kid(d, b, 0), s, kind, node_at(d, b).range, h);
                }
            }
        }
        {
            SchemeIndices indices = node_at(d, bindings).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                {
                    if (is_sym(d, b) && sv_eq_cstr(h, "and-let*")) {
                        ref(d, b, s, false);
                        continue;
                    }
                    if (!is_list(d, b)) continue;
                    const int name = kid(d, b, 0);
                    if (!is_sym(d, name)) {
                        walk(d, name, seq ? s : scope, MODE_CODE); // and-let*'s (expr) clause
                        continue;
                    }
                    if (rec) {
                        walk_kids(d, b, 1, s, MODE_CODE);
                        continue;
                    }
                    walk_kids(d, b, 1, seq ? s : loop_scope, MODE_CODE);
                    arena_push(&d->arena, &names, name);
                    const int id = bind(d, name, s, kind, node_at(d, b).range, origin);
                    Binding *nb = &d->bindings.items[(size_t)id];
                    if (!rec) value_shape(d, kid(d, b, 1), nb);
                    if (sv_eq_cstr(h, "and-let*")) nb->exported = true; // its value is a test, whether read or not
                }
            }
        }
    }
    // `(let ((x e) ...) body ...)` is a template (a nanopass pattern, a
    // macro's output), not a let.
    bool templ = false;
    for (size_t k = at; k < nkids(d, form); k++)
        if (is_sym(d, kid(d, form, k)) && sv_eq_cstr(node_at(d, kid(d, form, k)).name, "...")) templ = true;
    if (is_list(d, bindings)) {
        SchemeIndices indices = node_at(d, bindings).kids;
        for (size_t idx = 0; idx < indices.len; idx++) {
            int b = indices.items[idx];
            if (is_sym(d, b) && sv_eq_cstr(node_at(d, b).name, "...")) templ = true;
        }
    }
    if (templ) {
        {
            SchemeIndices indices = names;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int n = indices.items[idx];
                d->bindings.items[(size_t)(d->def_binding[n])].exported = true;
            }
        }
    } else if (!seq) {
        duplicates(d, names, h, SV_LIT("duplicate bound variable"));
    }
    walk_body(d, node_at(d, form).kids, at + 1, s, false);
}

static void walk_do(IndexedDocument *d, int form, int scope) {
    const int specs = kid(d, form, 1);
    const int s = new_scope(d, scope, node_at(d, form).range);
    SchemeIndices names = {0};
    if (is_list(d, specs)) {
        {
            SchemeIndices indices = node_at(d, specs).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (is_list(d, b)) walk(d, kid(d, b, 1), scope, MODE_CODE);
            }
        }
        {
            SchemeIndices indices = node_at(d, specs).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (is_list(d, b) && is_sym(d, kid(d, b, 0))) {
                    arena_push(&d->arena, &names, kid(d, b, 0));
                    bind(d, kid(d, b, 0), s, BK_LEXICAL, node_at(d, b).range, SV_LIT("do"));
                }
            }
        }
        {
            SchemeIndices indices = node_at(d, specs).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (is_list(d, b)) walk_kids(d, b, 2, s, MODE_CODE);
            }
        }
    }
    duplicates(d, names, SV_LIT("do"), SV_LIT("duplicate identifier in argument list"));
    if (is_list(d, kid(d, form, 2))) walk_kids(d, kid(d, form, 2), 0, s, MODE_CODE);
    walk_kids(d, form, 3, s, MODE_CODE);
}

static void let_values(IndexedDocument *d, int form, int scope, bool seq) {
    const int s = new_scope(d, scope, node_at(d, form).range);
    if (is_list(d, kid(d, form, 1))) {
        {
            SchemeIndices indices = node_at(d, kid(d, form, 1)).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                {
                    if (!is_list(d, b)) continue;
                    walk_kids(d, b, 1, seq ? s : scope, MODE_CODE);
                    bind_formals(d, kid(d, b, 0), 0, s, BK_DESTRUCTURED,
                                 seq ? SV_LIT("let*-values") : SV_LIT("let-values"), false,
                                 seq ? SV_LIT("let*-values") : SV_LIT("let-values"));
                }
            }
        }
    }
    walk_body(d, node_at(d, form).kids, 2, s, false);
}

static void call(IndexedDocument *d, int form, int scope) {
    const SchemeNode f = node_at(d, form);
    const int head = f.kids.items[0];
    const int b = ref(d, head, scope, false);
    const int argc = (int)f.kids.len - 1;
    if (b < 0) {
        const StrView hn = node_at(d, head).name;
        if (sv_eq_cstr(hn, "include") || sv_eq_cstr(hn, "include-ci") || sv_eq_cstr(hn, "include-from-path") ||
            sv_eq_cstr(hn, "the-environment") || sv_eq_cstr(hn, "load") || sv_eq_cstr(hn, "primitive-load") ||
            sv_eq_cstr(hn, "local-eval"))
            for (int s = scope; s >= 0; s = d->scopes.items[(size_t)s].parent)
                d->scopes.items[(size_t)s].opaque = true;
    }
    bool keywords = false;
    for (size_t k = 1; k < f.kids.len; k++)
        if (node_at(d, f.kids.items[k]).kind == SCM_KEYWORD) keywords = true;
    // A reader error inside the call (another Scheme's `#"..."` or
    // `#/re/`) leaves its operands miscounted.
    bool damaged = false;
    for (size_t ei = 0; ei < d->read.errors.len; ei++)
        if (scheme_range_contains(f.range, d->read.errors.items[ei].range.line, d->read.errors.items[ei].range.col))
            damaged = true;
    if (!f.dotted && !damaged) check_arity(d, head, b, argc, keywords);
    // The operands of a macro need not be code (Guix's record
    // constructors, with-cps's `$`, set-field's field paths): inside one,
    // calls are not judged.
    const bool macro = !operands_are_code(d, head, b);
    if (macro) d->in_macro_use++;
    walk_kids(d, form, 1, scope, MODE_CODE);
    if (macro) d->in_macro_use--;
}

// Whether a call's operands are expressions: a procedure's are, and so
// are those of the core forms that take expressions; a macro's or an
// unknown name's may be anything.
static bool operands_are_code(IndexedDocument *d, int head, int b) {
    if (b >= 0) return d->bindings.items[(size_t)b].kind != BK_MACRO;
    const StrView name = node_at(d, head).name;
    static const char *const kCodeSyntax[] = {
        "if",
        "when",
        "unless",
        "cond",
        "else",
        "=>",
        "and",
        "or",
        "begin",
        "delay",
        "delay-force",
        "make-promise",
        "lazy",
        "assert",
        "cons-stream",
        "while",
        "false-if-exception",
        "with-mutex",
        "with-throw-handler",
        "unwind-protect",
        "dynamic-wind",
        "define-inlinable",
        "case-lambda",
        "test-assert",
        "test-equal",
        "test-eqv",
        "test-eq",
        "test-approximate",
        "test-error",
        "test-group",
        "test-begin",
        "test-end",
        "include",
        "include-ci",
        "the-environment",
        "assq-ref",
        "start-stack",
        "with-continuation-barrier",
        "%",
        "reset",
        "shift",
        "call-with-prompt",
        "future",
        "touch",
        "λ",
    };
    if (has_word(kCodeSyntax, sizeof(kCodeSyntax) / sizeof(*kCodeSyntax), name)) return true;
    SchemeVocabSpan span = scheme_vocab(name);
    if (span.begin == span.end) return false;
    for (const SchemeVocabEntry *e = span.begin; e != span.end; e++)
        if (e->kind == SCHEME_VOCAB_SYNTAX) return false;
    return true;
}

static void check_arity(IndexedDocument *d, int head, int b, int argc, bool keywords) {
    if (d->in_macro_use > 0) return;
    const StrView name = node_at(d, head).name;
    Arity a = {0};
    if (b >= 0) {
        const Binding bd = d->bindings.items[(size_t)b];
        if (!bd.arity.known || bd.assigned || bd.def_count > 1 || (!bd.arity.clauses.len)) return;
        a = bd.arity;
    } else {
        if (!d->declares_imports || d->unknown_imports || keywords) return; // a keyword operand may be a #:key argument
        SchemeVocabSpan span = scheme_vocab(name);
        if (span.begin == span.end) return;
        bool any = false;
        for (const SchemeVocabEntry *e = span.begin; e != span.end; e++) {
            const bool visible =
                (d->guile_visible && !strcmp(e->module, "guile")) || scheme_has(d->modules, sv_from_cstr(e->module));
            if (!visible) continue;
            if (e->kind != SCHEME_VOCAB_PROCEDURE || e->min_args < 0 || e->max_args == -2) return;
            arena_push(&d->arena, &a.clauses, ((Clause){e->min_args, e->max_args}));
            any = true;
        }
        if (!any) return;
        a.known = true;
    }
    if (accepts(a, argc)) return;
    diag(
        d, node_at(d, head).range, 2, SV_LIT("wrong-arity"),
        indexed_concat(&d->arena, name, SV_LIT(" takes "), arity_text(d, a), SV_LIT(", given "), integer_text(d, argc)),
        false);
}

static void walk_form(IndexedDocument *d, int form, int scope) {
    const SchemeNode f = node_at(d, form);
    if ((!f.kids.len)) return;
    const int head = f.kids.items[0];
    if (!is_sym(d, head)) {
        walk_kids(d, form, 0, scope, MODE_CODE);
        return;
    }
    const StrView h = node_at(d, head).name;
    const int local = lookup(d, scope, h);
    if (local >= 0 && d->bindings.items[(size_t)local].scope != 0) {
        call(d, form, scope);
        return;
    }
    if (local >= 0) ref(d, head, scope, false);
    if (sv_eq_cstr(h, "quote") || sv_eq_cstr(h, "@") || sv_eq_cstr(h, "@@") || sv_eq_cstr(h, "define-module") ||
        sv_eq_cstr(h, "use-modules") || sv_eq_cstr(h, "import") || sv_eq_cstr(h, "export") ||
        sv_eq_cstr(h, "export!") || sv_eq_cstr(h, "export-syntax") || sv_eq_cstr(h, "re-export") ||
        sv_eq_cstr(h, "re-export-syntax") || sv_eq_cstr(h, "select-module") || sv_eq_cstr(h, "define-peg-pattern") ||
        sv_eq_cstr(h, "define-peg-string-patterns")) {
        if (sv_eq_cstr(h, "export") || sv_eq_cstr(h, "export!") || sv_eq_cstr(h, "export-syntax") ||
            sv_eq_cstr(h, "re-export"))
            export_list(d, form, 1);
        return;
    }
    if (sv_eq_cstr(h, "quasiquote")) {
        quasi(d, kid(d, form, 1), scope, 1, false);
    } else if (sv_eq_cstr(h, "gexp")) {
        quasi(d, kid(d, form, 1), scope, 1, true);
    } else if (sv_eq_cstr(h, "syntax") || sv_eq_cstr(h, "quasisyntax")) {
        walk(d, kid(d, form, 1), scope, MODE_TEMPLATE);
    } else if (is_define(h)) {
        walk_define(d, form, scope);
    } else if (sv_eq_cstr(h, "define-syntax") || sv_eq_cstr(h, "define-syntax-parameter") ||
               sv_eq_cstr(h, "let-syntax-parameter")) {
        walk_kids(d, form, 2, scope, MODE_CODE);
    } else if (sv_eq_cstr(h, "define-syntax-rule")) {
        const int pat = kid(d, form, 1);
        const int s = new_scope(d, scope, f.range);
        SchemeIndices bound = {0};
        if (is_list(d, pat))
            for (size_t k = 1; k < nkids(d, pat); k++)
                syntax_pattern(d, kid(d, pat, k), s, (IndexedStrings){0}, SV_LIT("..."), &bound);
        walk_kids(d, form, 2, s, MODE_TEMPLATE);
    } else if (sv_eq_cstr(h, "define-macro") || sv_eq_cstr(h, "define-macro*")) {
        const int pat = kid(d, form, 1);
        if (is_list(d, pat)) {
            const int s = new_scope(d, scope, f.range);
            bind_formals(d, pat, 1, s, BK_PARAM, SV_LIT("macro parameter"), false, SV_LIT("define-macro"));
            walk_body(d, f.kids, 2, s, false);
        } else {
            walk_kids(d, form, 2, scope, MODE_CODE);
        }
    } else if (sv_eq_cstr(h, "defmacro")) {
        const int s = new_scope(d, scope, f.range);
        bind_formals(d, kid(d, form, 2), 0, s, BK_PARAM, SV_LIT("macro parameter"), false, SV_LIT("defmacro"));
        walk_body(d, f.kids, 3, s, false);
    } else if (sv_eq_cstr(h, "define-values")) {
        walk_kids(d, form, 2, scope, MODE_CODE);
    } else if (sv_eq_cstr(h, "define-record-type*")) {
        for (size_t k = 5; k < nkids(d, form); k++) {
            const int x = kid(d, form, k);
            if (!is_list(d, x)) continue;
            for (size_t j = 2; j < nkids(d, x); j++)
                if (is_list(d, kid(d, x, j)))
                    walk_kids(d, kid(d, x, j), 1, scope, MODE_CODE); // (default expr), (sanitize proc)
        }
    } else if (sv_eq_cstr(h, "define-record-type") || sv_eq_cstr(h, "define-condition-type") ||
               sv_eq_cstr(h, "define-generic") || sv_eq_cstr(h, "define-accessor")) {
        if (sv_eq_cstr(h, "define-condition-type")) walk(d, kid(d, form, 2), scope, MODE_CODE);
        // Record clauses are names, not code; (protocol expr) / (parent p) are code in R6RS.
        for (size_t k = 2; k < nkids(d, form); k++) {
            const StrView ch = head_name(d, kid(d, form, k));
            if (sv_eq_cstr(ch, "protocol") || sv_eq_cstr(ch, "parent") || sv_eq_cstr(ch, "parent-rtd"))
                walk_kids(d, kid(d, form, k), 1, scope, MODE_CODE);
        }
    } else if (sv_eq_cstr(h, "define-class")) {
        if (is_list(d, kid(d, form, 2))) walk_kids(d, kid(d, form, 2), 0, scope, MODE_CODE);
        for (size_t k = 3; k < nkids(d, form); k++) {
            const int slot = kid(d, form, k);
            if (!is_list(d, slot)) {
                walk(d, slot, scope, MODE_CODE);
                continue;
            }
            for (size_t j = 1; j + 1 < nkids(d, slot); j += 2) {
                const int kw = kid(d, slot, j);
                if (is_keyword(d, kw, "accessor") || is_keyword(d, kw, "getter") || is_keyword(d, kw, "setter"))
                    continue;
                walk(d, kid(d, slot, j + 1), scope, MODE_CODE);
            }
        }
    } else if (sv_eq_cstr(h, "define-method")) {
        const int head2 = kid(d, form, 1);
        const int s = new_scope(d, scope, f.range);
        if (is_list(d, head2))
            bind_formals(d, head2, 1, s, BK_PARAM, SV_LIT("method parameter"), true, SV_LIT("define-method"));
        walk_body(d, f.kids, 2, s, false);
    } else if (is_lambda(h)) {
        lambda(d, form, 1, scope, SV_LIT("parameter"), sv_eq_cstr(h, "lambda*") ? SV_LIT("lambda*") : SV_LIT("lambda"));
    } else if (sv_eq_cstr(h, "case-lambda") || sv_eq_cstr(h, "case-lambda*")) {
        for (size_t k = 1; k < f.kids.len; k++)
            if (is_list(d, kid(d, form, k)))
                lambda(d, kid(d, form, k), 0, scope, SV_LIT("parameter"), SV_LIT("lambda"));
    } else if (sv_eq_cstr(h, "let") || sv_eq_cstr(h, "let*") || sv_eq_cstr(h, "letrec") || sv_eq_cstr(h, "letrec*") ||
               sv_eq_cstr(h, "and-let*")) {
        let(d, form, scope, h);
    } else if (sv_eq_cstr(h, "do")) {
        walk_do(d, form, scope);
    } else if (sv_eq_cstr(h, "let-values") || sv_eq_cstr(h, "let*-values")) {
        let_values(d, form, scope, sv_eq_cstr(h, "let*-values"));
    } else if (sv_eq_cstr(h, "receive")) {
        walk(d, kid(d, form, 2), scope, MODE_CODE);
        const int s = new_scope(d, scope, f.range);
        bind_formals(d, kid(d, form, 1), 0, s, BK_DESTRUCTURED, SV_LIT("receive"), false, SV_LIT("receive"));
        walk_body(d, f.kids, 3, s, false);
    } else if (sv_eq_cstr(h, "let-optional") || sv_eq_cstr(h, "let-optional*") || sv_eq_cstr(h, "let-keywords") ||
               sv_eq_cstr(h, "let-keywords*")) {
        walk(d, kid(d, form, 1), scope, MODE_CODE);
        const size_t at = sv_starts_with(h, SV_LIT("let-keywords")) ? 3 : 2;
        if (at == 3) walk(d, kid(d, form, 2), scope, MODE_CODE);
        const int s = new_scope(d, scope, f.range);
        if (is_list(d, kid(d, form, at))) {
            SchemeIndices indices = node_at(d, kid(d, form, at)).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                {
                    const int name = is_list(d, b) ? kid(d, b, 0) : b;
                    if (is_list(d, b)) walk_kids(d, b, 1, s, MODE_CODE);
                    if (is_sym(d, name)) bind(d, name, s, BK_DESTRUCTURED, node_at(d, b).range, h);
                }
            }
        }
        walk_body(d, f.kids, at + 1, s, false);
    } else if (sv_eq_cstr(h, "let-syntax") || sv_eq_cstr(h, "letrec-syntax")) {
        const int s = new_scope(d, scope, f.range);
        if (is_list(d, kid(d, form, 1))) {
            {
                SchemeIndices indices = node_at(d, kid(d, form, 1)).kids;
                for (size_t idx = 0; idx < indices.len; idx++) {
                    int b = indices.items[idx];
                    if (is_list(d, b) && is_sym(d, kid(d, b, 0)))
                        bind(d, kid(d, b, 0), s, BK_MACRO, node_at(d, b).range, h);
                }
            }
            {
                SchemeIndices indices = node_at(d, kid(d, form, 1)).kids;
                for (size_t idx = 0; idx < indices.len; idx++) {
                    int b = indices.items[idx];
                    if (is_list(d, b)) walk_kids(d, b, 1, sv_eq_cstr(h, "letrec-syntax") ? s : scope, MODE_CODE);
                }
            }
        }
        walk_body(d, f.kids, 2, s, false);
    } else if (sv_eq_cstr(h, "syntax-rules")) {
        syntax_rules(d, form, scope);
    } else if (sv_eq_cstr(h, "syntax-case")) {
        syntax_case(d, form, scope);
    } else if (sv_eq_cstr(h, "with-syntax")) {
        const int s = new_scope(d, scope, f.range);
        SchemeIndices bound = {0};
        if (is_list(d, kid(d, form, 1))) {
            SchemeIndices indices = node_at(d, kid(d, form, 1)).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (is_list(d, b)) {
                    walk_kids(d, b, 1, scope, MODE_CODE);
                    syntax_pattern(d, kid(d, b, 0), s, (IndexedStrings){0}, SV_LIT("..."), &bound);
                }
            }
        }
        walk_body(d, f.kids, 2, s, false);
    } else if (sv_eq_cstr(h, "match") || sv_eq_cstr(h, "match-lambda") || sv_eq_cstr(h, "match-lambda*")) {
        const size_t at = sv_eq_cstr(h, "match") ? 2 : 1;
        if (sv_eq_cstr(h, "match")) walk(d, kid(d, form, 1), scope, MODE_CODE);
        for (size_t k = at; k < f.kids.len; k++)
            match_clause(d, kid(d, form, k), scope);
    } else if (sv_eq_cstr(h, "match-let") || sv_eq_cstr(h, "match-let*") || sv_eq_cstr(h, "match-letrec")) {
        if (is_sym(d, kid(d, form, 1))) { // named match-let
            call(d, form, scope);
            return;
        }
        const int s = new_scope(d, scope, f.range);
        SchemeIndices bound = {0};
        if (is_list(d, kid(d, form, 1))) {
            SchemeIndices indices = node_at(d, kid(d, form, 1)).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                if (is_list(d, b)) {
                    walk_kids(d, b, 1, sv_eq_cstr(h, "match-let") ? scope : s, MODE_CODE);
                    match_pattern(d, kid(d, b, 0), s, &bound);
                }
            }
        }
        walk_body(d, f.kids, 2, s, false);
    } else if (sv_eq_cstr(h, "parameterize") || sv_eq_cstr(h, "with-fluids") || sv_eq_cstr(h, "with-fluids*") ||
               sv_eq_cstr(h, "fluid-let") || sv_eq_cstr(h, "syntax-parameterize") || sv_eq_cstr(h, "with-parameters")) {
        // ((param value) ...) body: both halves of each pair are expressions.
        if (is_list(d, kid(d, form, 1))) {
            SchemeIndices indices = node_at(d, kid(d, form, 1)).kids;
            for (size_t idx = 0; idx < indices.len; idx++) {
                int b = indices.items[idx];
                {
                    if (is_list(d, b))
                        walk_kids(d, b, 0, scope, MODE_CODE);
                    else
                        walk(d, b, scope, MODE_CODE);
                }
            }
        }
        walk_body(d, f.kids, 2, new_scope(d, scope, f.range), false);
    } else if (sv_eq_cstr(h, "guard")) {
        const int spec = kid(d, form, 1);
        const int s = new_scope(d, scope, is_list(d, spec) ? node_at(d, spec).range : f.range);
        if (is_list(d, spec) && is_sym(d, kid(d, spec, 0))) {
            bind(d, kid(d, spec, 0), s, BK_PARAM, node_at(d, spec).range, SV_LIT("guard"));
            walk_kids(d, spec, 1, s, MODE_CODE);
        }
        walk_body(d, f.kids, 2, new_scope(d, scope, f.range), false);
    } else if (sv_eq_cstr(h, "case")) {
        walk(d, kid(d, form, 1), scope, MODE_CODE);
        for (size_t k = 2; k < f.kids.len; k++) {
            const int clause = kid(d, form, k);
            if (is_list(d, clause)) walk_kids(d, clause, 1, scope, MODE_CODE);
        }
    } else if (sv_eq_cstr(h, "define-library")) {
        for (size_t k = 2; k < f.kids.len; k++) {
            const int decl = kid(d, form, k);
            if (sv_eq_cstr(head_name(d, decl), "begin")) walk_kids(d, decl, 1, scope, MODE_CODE);
        }
    } else if (sv_eq_cstr(h, "library")) {
        for (size_t k = 2; k < f.kids.len; k++) {
            const StrView dh = head_name(d, kid(d, form, k));
            if (!sv_eq_cstr(dh, "export") && !sv_eq_cstr(dh, "import")) walk(d, kid(d, form, k), scope, MODE_CODE);
        }
    } else if (sv_eq_cstr(h, "cond-expand")) {
        for (size_t k = 1; k < f.kids.len; k++)
            if (is_list(d, kid(d, form, k))) walk_kids(d, kid(d, form, k), 1, scope, MODE_CODE); // declared by the body
    } else if (sv_eq_cstr(h, "eval-when")) {
        walk_kids(d, form, 2, scope, MODE_CODE);
    } else if (sv_eq_cstr(h, "set!")) {
        if (is_sym(d, kid(d, form, 1)))
            ref(d, kid(d, form, 1), scope, true);
        else
            walk(d, kid(d, form, 1), scope, MODE_CODE);
        walk_kids(d, form, 2, scope, MODE_CODE);
    } else if (sv_eq_cstr(h, "begin") && scope != 0) {
        walk_kids(d, form, 1, scope, MODE_CODE);
    } else {
        call(d, form, scope);
    }
}

static void walk_define(IndexedDocument *d, int form, int scope) {
    const DefTarget t = target(d, form);
    if (t.name < 0) {
        walk_kids(d, form, 1, scope, MODE_CODE);
        return;
    }
    if (d->def_binding[t.name] < 0) {
        // A define where definitions are not expected -- an operand of a
        // macro (boot-9's define-values*, a compile-time-case clause):
        // bind it here, but what it is for is the macro's business.
        declare(d, form, scope, scope == 0, NULL);
        int def_id = d->def_binding[t.name];
        if (def_id >= 0) d->bindings.items[(size_t)def_id].exported = true;
    }
    if (t.formals < 0) {
        walk_kids(d, form, 2, scope, MODE_CODE);
        return;
    }
    const int s = new_scope(d, scope, node_at(d, form).range);
    const StrView origin = indexed_concat(&d->arena, SV_LIT("parameter of "), node_at(d, t.name).name);
    StrView what = sv_eq_cstr(head_name(d, form), "define*") || sv_eq_cstr(head_name(d, form), "define*-public")
                       ? SV_LIT("lambda*")
                       : SV_LIT("lambda");
    bind_formals(d, t.formals, 1, s, BK_PARAM, origin, false, what);
    for (size_t i = t.outer.len; i-- > 0;)
        bind_formals(d, t.outer.items[i], 1, s, BK_PARAM, origin, false, what);
    walk_body(d, node_at(d, form).kids, 2, s, false);
}

static void unused(IndexedDocument *d) {
    for (size_t bi = 0; bi < d->bindings.len; bi++) {
        const Binding b = d->bindings.items[bi];
        if (b.reads > 0 || b.exported || is_ignored_name(b.name)) continue;
        const Scope sc = d->scopes.items[(size_t)(b.scope)];
        if (sc.opaque || after_read_error(d, sc.range.end_line, sc.range.end_col)) continue;
        switch (b.kind) {
            case BK_LEXICAL:
                diag(d, b.range, 2, SV_LIT("unused-variable"),
                     indexed_concat(&d->arena, SV_LIT("unused variable "), b.name,
                                    (b.assigned ? SV_LIT(" (only assigned)") : SV_LIT(""))),
                     true);
                break;
            case BK_INTERNAL:
                diag(d, b.range, 2, SV_LIT("unused-definition"),
                     indexed_concat(&d->arena, SV_LIT("unused local definition "), b.name), true);
                break;
            case BK_PARAM:
                diag(d, b.range, 4, SV_LIT("unused-parameter"),
                     indexed_concat(&d->arena, SV_LIT("unused parameter "), b.name), true);
                break;
            case BK_DESTRUCTURED:
                if (b.scope != 0)
                    diag(d, b.range, 4, SV_LIT("unused-destructured"),
                         indexed_concat(&d->arena, SV_LIT("unused variable "), b.name), true);
                break;
            default: break;
        }
    }
}
static int by_position(const void *left, const void *right, void *ctx) {
    (void)ctx;
    const IndexedDiagnostic *a = left, *b = right;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    return (a->range.col > b->range.col) - (a->range.col < b->range.col);
}
IndexedDocument *indexed_analyze(IndexedWorkspace *ws, StrView source, StrView path) {
    IndexedDocument *d = xcalloc(1, sizeof(*d));
    d->workspace = ws;
    d->guile_visible = true;
    d->path = indexed_keep(&d->arena, path);
    d->lines = indexed_lines(&d->arena, indexed_keep(&d->arena, source));
    Str normalized = {0};
    for (size_t i = 0; i < d->lines.len; i++) {
        if (i) str_push(&normalized, '\n');
        str_append(&normalized, d->lines.items[i]);
    }
    d->read = scheme_read(str_view(&normalized));
    str_free(&normalized);
    size_t n = d->read.nodes.len;
    d->occ_of_node = arena_alloc(&d->arena, xmul(n, sizeof(int)));
    d->def_binding = arena_alloc(&d->arena, xmul(n, sizeof(int)));
    for (size_t i = 0; i < n; i++)
        d->occ_of_node[i] = d->def_binding[i] = -1;
    for (size_t i = 0; i < d->read.errors.len; i++) {
        SchemeReadError e = d->read.errors.items[i];
        IndexedDiagnostic item = {.range = to_lsp(e.range), .severity = 1, .code = e.code, .message = e.message};
        arena_push(&d->arena, &d->diags, item);
    }
    run(d);
    sort_stable(d->diags.items, d->diags.len, sizeof(IndexedDiagnostic), by_position, NULL);
    return d;
}
void indexed_document_free(IndexedDocument *d) {
    if (!d) return;
    scheme_read_free(&d->read);
    arena_free(&d->arena);
    free(d);
}
IndexedDiagnostics indexed_diagnostics(IndexedQuery q) {
    return q.doc->diags;
}
