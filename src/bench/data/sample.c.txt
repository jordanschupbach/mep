#include "clojure_lsp_analysis.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// --- helpers ---------------------------------------------------------------------

bool clj_before(CljRange a, CljRange b) { return a.line != b.line ? a.line < b.line : a.col < b.col; }

static StrView arena_view(Arena *arena, StrView s) {
    char *p = arena_strndup(arena, s.ptr ? s.ptr : "", s.len);
    return sv_make(p, s.len);
}

static StrView arena_cat3(Arena *arena, StrView a, StrView b, StrView c) {
    const size_t n = a.len + b.len + c.len;
    char *p = arena_alloc(arena, n + 1);
    if (a.len) memcpy(p, a.ptr, a.len);
    if (b.len) memcpy(p + a.len, b.ptr, b.len);
    if (c.len) memcpy(p + a.len + b.len, c.ptr, c.len);
    p[n] = '\0';
    return sv_make(p, n);
}

static StrView arena_str(Arena *arena, const Str *s) { return arena_view(arena, str_view(s)); }

StrView clj_extension(Arena *arena, StrView path) {
    const size_t slash = sv_rfind_char(path, '/');
    const StrView base = sv_tail(path, slash == SV_NPOS ? 0 : slash + 1);
    const size_t dot = sv_rfind_char(base, '.');
    if (dot == SV_NPOS) return SV_LIT("clj");
    const StrView e = arena_view(arena, sv_tail(base, dot + 1));
    char *p = (char *)e.ptr;
    for (size_t i = 0; i < e.len; i++) {
        if (p[i] >= 'A' && p[i] <= 'Z') p[i] = (char)(p[i] - 'A' + 'a');
    }
    return e;
}

void clj_node_text(const CljAnalysis *a, int node, Str *out) {
    const CljRange r = clj_at(&a->read, node)->range;
    if (r.line < 0 || r.line >= (int)a->line_count) return;
    for (int l = r.line; l <= r.end_line && l < (int)a->line_count; l++) {
        const StrView s = a->lines[l];
        const size_t from = l == r.line ? (size_t)r.col : 0;
        const size_t to = l == r.end_line ? (size_t)r.end_col : s.len;
        if (from <= s.len) str_append(out, sv_sub(s, from, (to < s.len ? to : s.len) - from));
        if (l != r.end_line) str_push(out, '\n');
    }
}

static StrView node_text(CljAnalysis *a, int node) {
    Str s = STR_INIT;
    clj_node_text(a, node, &s);
    const StrView v = arena_str(&a->arena, &s);
    str_free(&s);
    return v;
}

const StrView *clj_map_view(const StrMap *m, StrView key) { return strmap_get(m, key); }

size_t *clj_sorted(const StrMap *m) { return strmap_sorted_order(m); }

static void set_add(StrMap *m, StrView key) { (void)strmap_put(m, key, NULL); }
static bool set_has(const StrMap *m, StrView key) { return strmap_has(m, key); }
static void map_set(StrMap *m, StrView key, StrView value) { *(StrView *)strmap_put(m, key, NULL) = value; }

int clj_first_var_named(const CljAnalysis *a, StrView name) {
    const CljVarChain *c = strmap_get(&a->var_index, name);
    return c ? c->first : -1;
}

size_t clj_count_vars_named(const CljAnalysis *a, StrView name) {
    size_t n = 0;
    for (int k = clj_first_var_named(a, name); k >= 0; k = a->vars.items[k].next_same) n++;
    return n;
}

static bool contains_range(CljRange outer, CljRange inner) {
    return !clj_before(inner, outer) &&
           (inner.end_line != outer.end_line ? inner.end_line < outer.end_line : inner.end_col <= outer.end_col);
}

static bool eqc(StrView s, const char *c) { return sv_eq_cstr(s, c); }

static StrView text_of(const CljNode *n) { return str_view(&n->text); }
static StrView ns_of(const CljNode *n) { return str_view(&n->ns); }
static StrView name_of(const CljNode *n) { return str_view(&n->name); }

static bool is_sym(const CljNode *n) { return n->kind == CLJ_NODE_SYMBOL; }

// clojure.core's defining forms, by what they define.
static const char *const kDefForms[] = {"def",      "defn",         "defn-",   "defmacro",  "defonce",
                                        "definline", "defmulti",    "defprotocol", "defrecord", "deftype",
                                        "definterface", "declare", "defstruct", "deftest"};

static const char *def_form_kind(StrView head) {
    for (size_t i = 0; i < sizeof kDefForms / sizeof kDefForms[0]; i++) {
        if (eqc(head, kDefForms[i])) return kDefForms[i];
    }
    return NULL;
}

// A borrowed or arena-owned list of node indices.
typedef struct Ints {
    const int *items;
    size_t len;
} Ints;

typedef ARRAY(int) IntList;

typedef enum Platform { PLATFORM_CLJ, PLATFORM_CLJS, PLATFORM_BOTH } Platform;

typedef struct Walker {
    CljAnalysis *a;
    const CljReadResult *r;
    ARRAY(StrMap) scopes;  // name -> int binding (-2: &form, &env, this)
    int top;
    int quote;         // inside ' (data)
    int syntax_quote;  // inside ` (a template)
    int comment;       // inside (comment ...)
    int fn;            // inside a fn body
    int unknown;       // inside an unknown macro's call
    Platform platform;
    bool top_level;    // defs() is at a top-level form (or in a top-level do)
    int fn_literal;
    int insert;        // a threading macro inserts this many arguments into the next call
} Walker;

static const CljNode *N(const Walker *w, int k) { return clj_at(w->r, k); }

// A collection's forms, a #?@ spliced as the JVM reads it: its :clj
// (else :default, else first) branch. The other branches are another
// platform's code; diagnostics look at their names separately.
static Ints kids_of(Walker *w, int k) {
    const CljNode *n = N(w, k);
    bool splices = false;
    for (size_t i = 0; i < n->kids.len; i++) {
        if (N(w, n->kids.items[i])->kind == CLJ_NODE_READ_COND_SPLICING) splices = true;
    }
    if (!splices) {
        Ints out = {n->kids.items, n->kids.len};
        return out;
    }
    IntList out = ARRAY_INIT;
    for (size_t i = 0; i < n->kids.len; i++) {
        const int kid = n->kids.items[i];
        const CljNode *kn = N(w, kid);
        if (kn->kind == CLJ_NODE_READ_COND_SPLICING) {
            int chosen = -1;
            for (size_t p = 0; p + 1 < kn->kids.len; p += 2) {
                const CljNode *f = N(w, kn->kids.items[p]);
                if (chosen < 0) chosen = kn->kids.items[p + 1];
                if (f->kind == CLJ_NODE_KEYWORD && (eqc(name_of(f), "clj") || eqc(name_of(f), "default"))) {
                    chosen = kn->kids.items[p + 1];
                    break;
                }
            }
            if (chosen >= 0) {
                const CljNode *c = N(w, chosen);
                for (size_t x = 0; x < c->kids.len; x++) array_push(&out, c->kids.items[x]);
            }
            continue;
        }
        array_push(&out, kid);
    }
    int *copy = arena_alloc(&w->a->arena, (out.len ? out.len : 1) * sizeof(int));
    if (out.len) memcpy(copy, out.items, out.len * sizeof(int));
    Ints result = {copy, out.len};
    array_free(&out);
    return result;
}

// The forms of a reader conditional's branches (a splicing one's
// spliced), every platform's. Appended to `out`.
static void branches(Walker *w, int k, IntList *out) {
    const CljNode *n = N(w, k);
    for (size_t p = 1; p < n->kids.len; p += 2) {
        if (n->kind == CLJ_NODE_READ_COND_SPLICING) {
            const CljNode *b = N(w, n->kids.items[p]);
            for (size_t x = 0; x < b->kids.len; x++) array_push(out, b->kids.items[x]);
        } else {
            array_push(out, n->kids.items[p]);
        }
    }
}

// At a structural position (a parameter vector, a name): a reader
// conditional stands for its :clj (else :default, else first) branch.
static int struct_of(const Walker *w, int k) {
    const CljNode *n = N(w, k);
    if (n->kind != CLJ_NODE_READ_COND) return k;
    int first = -1;
    for (size_t p = 0; p + 1 < n->kids.len; p += 2) {
        const CljNode *f = N(w, n->kids.items[p]);
        if (first < 0) first = n->kids.items[p + 1];
        if (f->kind == CLJ_NODE_KEYWORD && (eqc(name_of(f), "clj") || eqc(name_of(f), "default")))
            return n->kids.items[p + 1];
    }
    return first < 0 ? k : first;
}

// Inside a call to a macro this server cannot see into, a name may be one
// the macro binds: not checked there.
static bool checked_here(const Walker *w) {
    return w->quote == 0 && w->syntax_quote == 0 && w->comment == 0 && w->unknown == 0 &&
           w->platform != PLATFORM_CLJS;
}

// Is a node in a branch of a reader conditional for another platform
// than the JVM's (:cljs, :cljr...)? Spliced forms lose the walk's
// platform, so this asks the tree.
static bool other_platform(const Walker *w, int node) {
    int cur = node;
    for (int p = N(w, node)->parent; p >= 0; cur = p, p = N(w, p)->parent) {
        const CljNode *pn = N(w, p);
        if (pn->kind != CLJ_NODE_READ_COND && pn->kind != CLJ_NODE_READ_COND_SPLICING) continue;
        for (size_t q = 1; q < pn->kids.len; q += 2) {
            if (pn->kids.items[q] != cur) continue;
            const CljNode *f = N(w, pn->kids.items[q - 1]);
            if (f->kind == CLJ_NODE_KEYWORD && !eqc(name_of(f), "clj") && !eqc(name_of(f), "default") &&
                !eqc(name_of(f), "bb"))
                return true;
        }
    }
    return false;
}

static void shape_sev(Walker *w, int node, const char *code, StrView msg, CljLspSeverity sev) {
    if (w->comment > 0 || w->quote > 0 || w->syntax_quote > 0) return;
    const CljShape d = {N(w, node)->range, sev, code, msg};
    array_push(&w->a->shape, d);
}

static void shape(Walker *w, int node, const char *code, StrView msg) { shape_sev(w, node, code, msg, CLJ_LSP_ERROR); }

// --- the vocabulary ---------------------------------------------------------------

static bool public_core(StrView name) {
    const CljCoreName *v = clj_lsp_core_var(SV_LIT("clojure.core"), name);
    return v && !v->is_private;
}

static bool has_namespace_vars(StrView ns) {
    size_t n = 0;
    (void)clj_lsp_namespace_vars(ns, &n);
    return n > 0;
}

// The compiler's special forms: no var can take their names over.
static bool is_special_form(StrView s) {
    if (clj_lsp_core_var(SV_LIT(""), s)) return true;
    static const char *const starred[] = {"fn*",      "let*",    "loop*",   "letfn*",
                                          "case*",    "reify*",  "deftype*", "import*",
                                          "clojure.core/import*"};
    for (size_t i = 0; i < sizeof starred / sizeof starred[0]; i++) {
        if (eqc(s, starred[i])) return true;
    }
    return false;
}

// --- the namespace ------------------------------------------------------------------

static StrView unquoted(Walker *w, int k) {
    const CljNode *n = N(w, k);
    if (n->kind == CLJ_NODE_QUOTE && n->kids.len) return unquoted(w, n->kids.items[0]);
    if (n->kind == CLJ_NODE_SYMBOL) {
        if (n->ns.len == 0) return name_of(n);
        return arena_cat3(&w->a->arena, ns_of(n), SV_LIT("/"), name_of(n));
    }
    return SV_LIT("");
}

static int unquote_of(const Walker *w, int k) {
    while (N(w, k)->kind == CLJ_NODE_QUOTE && N(w, k)->kids.len) k = N(w, k)->kids.items[0];
    return k;
}

static StrView dotted(Walker *w, StrView prefix, StrView name) {
    return prefix.len == 0 ? name : arena_cat3(&w->a->arena, prefix, SV_LIT("."), name);
}

static CljRequire new_require(void) {
    CljRequire rq;
    memset(&rq, 0, sizeof rq);
    rq.node = -1;
    rq.alias_node = -1;
    return rq;
}

// One libspec of :require/:use: `foo.bar`, `[foo.bar :as b :refer [x]]`,
// a prefix list `(foo bar baz)`, a string (ClojureScript's npm names).
static void libspec(Walker *w, int k, bool use, StrView prefix) {
    CljAnalysis *a = w->a;
    k = unquote_of(w, k);
    const CljNode *n = N(w, k);
    if (n->kind == CLJ_NODE_READ_COND || n->kind == CLJ_NODE_READ_COND_SPLICING) {
        IntList bs = ARRAY_INIT;
        branches(w, k, &bs);
        for (size_t i = 0; i < bs.len; i++) libspec(w, bs.items[i], use, prefix);
        array_free(&bs);
        return;
    }
    if (n->kind == CLJ_NODE_SYMBOL || n->kind == CLJ_NODE_STRING) {
        CljRequire rq = new_require();
        rq.ns = prefix.len == 0 ? (n->kind == CLJ_NODE_STRING ? name_of(n) : text_of(n)) : dotted(w, prefix, text_of(n));
        rq.node = k;
        rq.is_use = use;
        rq.refer_all = use;
        rq.side_effect = !use;
        if (use) set_add(&a->refer_all, rq.ns);
        array_push(&a->reqs, rq);
        return;
    }
    const Ints kids = kids_of(w, k);
    if (kids.len == 0) return;
    if (n->kind == CLJ_NODE_LIST) {  // a prefix list
        const StrView pre = text_of(N(w, kids.items[0]));
        const StrView next = prefix.len == 0 ? pre : dotted(w, prefix, pre);
        for (size_t p = 1; p < kids.len; p++) libspec(w, kids.items[p], use, next);
        return;
    }
    if (n->kind != CLJ_NODE_VECTOR) return;
    const CljNode *head = N(w, struct_of(w, kids.items[0]));
    if (head->kind != CLJ_NODE_SYMBOL && head->kind != CLJ_NODE_STRING) return;
    // [prefix [a :as x] b] -- a vector holding libspecs (an older prefix form)
    if (kids.len > 1 && (N(w, kids.items[1])->kind == CLJ_NODE_VECTOR || N(w, kids.items[1])->kind == CLJ_NODE_SYMBOL)) {
        bool all_specs = true;
        for (size_t p = 1; p < kids.len; p++) {
            if (N(w, kids.items[p])->kind == CLJ_NODE_KEYWORD) all_specs = false;
        }
        if (all_specs) {
            const StrView next = prefix.len == 0 ? text_of(head) : dotted(w, prefix, text_of(head));
            for (size_t p = 1; p < kids.len; p++) libspec(w, kids.items[p], use, next);
            return;
        }
    }
    CljRequire rq = new_require();
    rq.ns = head->kind == CLJ_NODE_STRING ? name_of(head)
                                          : (prefix.len == 0 ? text_of(head) : dotted(w, prefix, text_of(head)));
    rq.node = struct_of(w, kids.items[0]);
    rq.is_use = use;
    bool any = false, only = false;
    for (size_t p = 1; p + 1 < kids.len; p += 2) {
        const CljNode *opt = N(w, struct_of(w, kids.items[p]));
        const int val = struct_of(w, kids.items[p + 1]);
        if (opt->kind != CLJ_NODE_KEYWORD) continue;
        const StrView on = name_of(opt);
        if (eqc(on, "as") || eqc(on, "as-alias")) {
            if (is_sym(N(w, val))) {
                rq.alias = text_of(N(w, val));
                rq.alias_node = val;
                map_set(&a->aliases, rq.alias, rq.ns);
                any = true;
            }
        } else if (eqc(on, "refer") || eqc(on, "only") || eqc(on, "refer-macros")) {
            any = true;
            if (eqc(on, "only")) only = true;
            if (N(w, val)->kind == CLJ_NODE_KEYWORD && eqc(name_of(N(w, val)), "all")) {
                rq.refer_all = true;
                set_add(&a->refer_all, rq.ns);
            } else {
                const Ints xs = kids_of(w, val);
                for (size_t i = 0; i < xs.len; i++) {
                    const int x = xs.items[i];
                    if (!is_sym(N(w, x))) continue;
                    array_push(&rq.refer_nodes, x);
                    map_set(&a->refers, text_of(N(w, x)), rq.ns);
                }
            }
        } else if (eqc(on, "rename")) {
            const Ints m = kids_of(w, val);
            for (size_t q = 0; q + 1 < m.len; q += 2) {
                if (is_sym(N(w, m.items[q])) && is_sym(N(w, m.items[q + 1])))
                    map_set(&a->refers, text_of(N(w, m.items[q + 1])), rq.ns);
            }
        } else {
            any = true;  // :include-macros, :default...
        }
    }
    // :use refers the whole namespace unless :only says which names.
    if (use && !only) {
        rq.refer_all = true;
        set_add(&a->refer_all, rq.ns);
    }
    rq.side_effect = !any && !use;
    array_push(&a->reqs, rq);
}

static void import_spec(Walker *w, int k) {
    CljAnalysis *a = w->a;
    k = unquote_of(w, k);
    const CljNode *n = N(w, k);
    if (n->kind == CLJ_NODE_SYMBOL) {
        const StrView t = text_of(n);
        const size_t dot = sv_rfind_char(t, '.');
        set_add(&a->imports, dot == SV_NPOS ? t : sv_tail(t, dot + 1));
        return;
    }
    if (n->kind != CLJ_NODE_LIST && n->kind != CLJ_NODE_VECTOR) return;
    const Ints kids = kids_of(w, k);
    for (size_t p = 1; p < kids.len; p++) {
        if (is_sym(N(w, kids.items[p]))) set_add(&a->imports, text_of(N(w, kids.items[p])));
    }
}

static void refer_clojure(Walker *w, const int *args, size_t count) {
    CljAnalysis *a = w->a;
    for (size_t p = 0; p + 1 < count; p += 2) {
        const CljNode *opt = N(w, args[p]);
        const int val = unquote_of(w, args[p + 1]);
        if (opt->kind != CLJ_NODE_KEYWORD) continue;
        if (eqc(name_of(opt), "exclude")) {
            const Ints xs = kids_of(w, val);
            for (size_t i = 0; i < xs.len; i++) {
                if (is_sym(N(w, xs.items[i]))) set_add(&a->core_excluded, text_of(N(w, xs.items[i])));
            }
        } else if (eqc(name_of(opt), "only")) {
            a->core_only = true;
            const Ints xs = kids_of(w, val);
            for (size_t i = 0; i < xs.len; i++) {
                if (is_sym(N(w, xs.items[i]))) set_add(&a->core_only_names, text_of(N(w, xs.items[i])));
            }
        } else if (eqc(name_of(opt), "rename")) {
            const Ints m = kids_of(w, val);
            for (size_t q = 0; q + 1 < m.len; q += 2) {
                if (is_sym(N(w, m.items[q])) && is_sym(N(w, m.items[q + 1]))) {
                    map_set(&a->renames, text_of(N(w, m.items[q + 1])), text_of(N(w, m.items[q])));
                    set_add(&a->core_excluded, text_of(N(w, m.items[q])));
                }
            }
        }
    }
}

static void walk_namespace(Walker *w) {
    CljAnalysis *a = w->a;
    // Top-level forms, a top-level #?(...)'s branches included.
    IntList tops = ARRAY_INIT;
    for (size_t i = 0; i < w->r->top.len; i++) {
        const int t = w->r->top.items[i];
        if (N(w, t)->kind == CLJ_NODE_READ_COND || N(w, t)->kind == CLJ_NODE_READ_COND_SPLICING) {
            branches(w, t, &tops);
        } else {
            array_push(&tops, t);
        }
    }
    for (size_t ti = 0; ti < tops.len; ti++) {
        const int t = tops.items[ti];
        const CljNode *n = N(w, t);
        if (n->kind != CLJ_NODE_LIST) continue;
        const Ints kids = kids_of(w, t);
        if (kids.len == 0 || !is_sym(N(w, kids.items[0]))) continue;
        const StrView head = text_of(N(w, kids.items[0]));
        if (eqc(head, "ns") && a->ns_form < 0 && kids.len > 1 && is_sym(N(w, kids.items[1]))) {
            a->ns_form = t;
            a->ns_name_node = kids.items[1];
            a->ns_name = text_of(N(w, kids.items[1]));
            IntList clauses = ARRAY_INIT;
            for (size_t p = 2; p < kids.len; p++) {
                if (N(w, kids.items[p])->kind == CLJ_NODE_READ_COND) {
                    branches(w, kids.items[p], &clauses);
                } else {
                    array_push(&clauses, kids.items[p]);
                }
            }
            for (size_t ci = 0; ci < clauses.len; ci++) {
                const int clause = clauses.items[ci];
                const CljNode *c = N(w, clause);
                if (c->kind != CLJ_NODE_LIST && c->kind != CLJ_NODE_VECTOR) continue;  // [:require ...] works too
                const Ints ck = kids_of(w, clause);
                if (ck.len == 0 || N(w, ck.items[0])->kind != CLJ_NODE_KEYWORD) continue;
                const StrView what = name_of(N(w, ck.items[0]));
                const int *args = ck.items + 1;
                const size_t nargs = ck.len - 1;
                if (eqc(what, "require") || eqc(what, "require-macros")) {
                    for (size_t i = 0; i < nargs; i++) {
                        if (N(w, args[i])->kind != CLJ_NODE_KEYWORD) libspec(w, args[i], false, SV_LIT(""));
                    }
                } else if (eqc(what, "use") || eqc(what, "use-macros")) {
                    for (size_t i = 0; i < nargs; i++) {
                        if (N(w, args[i])->kind != CLJ_NODE_KEYWORD) libspec(w, args[i], true, SV_LIT(""));
                    }
                } else if (eqc(what, "import")) {
                    for (size_t i = 0; i < nargs; i++) import_spec(w, args[i]);
                } else if (eqc(what, "refer-clojure")) {
                    refer_clojure(w, args, nargs);
                }
            }
            array_free(&clauses);
            continue;
        }
        // The REPL-style forms a script uses instead.
        const int *args = kids.items + 1;
        const size_t nargs = kids.len - 1;
        if (eqc(head, "require") || eqc(head, "use")) {
            for (size_t i = 0; i < nargs; i++) {
                if (N(w, args[i])->kind != CLJ_NODE_KEYWORD) libspec(w, args[i], eqc(head, "use"), SV_LIT(""));
            }
        } else if (eqc(head, "import")) {
            for (size_t i = 0; i < nargs; i++) import_spec(w, args[i]);
        } else if (eqc(head, "refer-clojure")) {
            refer_clojure(w, args, nargs);
        } else if (eqc(head, "alias") && nargs == 2) {
            const StrView key = unquoted(w, args[0]);
            map_set(&a->aliases, key, unquoted(w, args[1]));
        } else if (eqc(head, "in-ns") && nargs > 0) {
            if (!sv_eq(unquoted(w, args[0]), a->ns_name)) a->has_in_ns = true;
        } else if (eqc(head, "refer") && nargs > 0) {
            set_add(&a->refer_all, unquoted(w, args[0]));
        }
    }
    array_free(&tops);
}

// --- definitions -----------------------------------------------------------------

static StrView collapse(Walker *w, StrView s) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c == ' ' || c == '\n' || c == '\t' || c == ',') {
            space = true;
            continue;
        }
        if (space && out.len && out.ptr[out.len - 1] != '[' && out.ptr[out.len - 1] != '{' && c != ']' && c != '}')
            str_push(&out, ' ');
        space = false;
        str_push(&out, c);
    }
    const StrView v = arena_str(&w->a->arena, &out);
    str_free(&out);
    return v;
}

static StrView collapsed_text(Walker *w, int node) { return collapse(w, node_text(w->a, node)); }

static StrView first_line(Walker *w, StrView s) {
    const size_t nl = sv_find_char(s, '\n', 0);
    StrView t = nl == SV_NPOS ? s : sv_sub(s, 0, nl);
    Str out = STR_INIT;
    if (t.len > 40) {
        str_append(&out, sv_sub(t, 0, 40));
        str_append_cstr(&out, "...");
    } else {
        str_append(&out, t);
    }
    if (nl != SV_NPOS && out.len <= 40) str_append_cstr(&out, " ...");
    const StrView v = arena_str(&w->a->arena, &out);
    str_free(&out);
    return v;
}

static StrView param_message(Walker *w, int node) {
    const StrView line = first_line(w, node_text(w->a, node));
    return arena_cat3(&w->a->arena, SV_LIT("Parameter declaration "), line, SV_LIT(" should be a vector"));
}

// A parameter vector's count: its forms up to `&` (a #? standing for
// its :clj branch), and whether a rest parameter follows.
static CljArity arity_of(Walker *w, int vec) {
    CljArity ar = {0, false};
    const Ints xs = kids_of(w, vec);
    for (size_t i = 0; i < xs.len; i++) {
        const int y = struct_of(w, xs.items[i]);
        if (N(w, y)->kind == CLJ_NODE_READ_COND) continue;
        if (is_sym(N(w, y)) && eqc(text_of(N(w, y)), "&")) {
            ar.variadic = true;
            break;
        }
        ar.fixed++;
    }
    return ar;
}

static void arglists(Walker *w, Ints kids, size_t p, CljViews *out, void *arities_list) {
    typedef ARRAY(CljArity) Arities;
    Arities *arities = arities_list;
    if (p >= kids.len) return;
    if (N(w, struct_of(w, kids.items[p]))->kind == CLJ_NODE_VECTOR) {
        array_push(out, collapsed_text(w, struct_of(w, kids.items[p])));
        if (arities) array_push(arities, arity_of(w, struct_of(w, kids.items[p])));
        return;
    }
    for (; p < kids.len; p++) {
        const int arity = struct_of(w, kids.items[p]);
        const Ints ar = kids_of(w, arity);
        if (N(w, arity)->kind == CLJ_NODE_LIST && ar.len && N(w, struct_of(w, ar.items[0]))->kind == CLJ_NODE_VECTOR) {
            array_push(out, collapsed_text(w, struct_of(w, ar.items[0])));
            if (arities) array_push(arities, arity_of(w, struct_of(w, ar.items[0])));
        }
    }
}

static void arglists_meta(Walker *w, int map, CljViews *out) {
    const Ints mk = kids_of(w, map);
    for (size_t q = 0; q + 1 < mk.len; q += 2) {
        if (N(w, mk.items[q])->kind != CLJ_NODE_KEYWORD || !eqc(name_of(N(w, mk.items[q])), "arglists")) continue;
        const int v = unquote_of(w, mk.items[q + 1]);
        if (N(w, v)->kind != CLJ_NODE_LIST && N(w, v)->kind != CLJ_NODE_VECTOR) continue;
        CljViews got = ARRAY_INIT;
        const Ints xs = kids_of(w, v);
        for (size_t i = 0; i < xs.len; i++) {
            if (N(w, xs.items[i])->kind == CLJ_NODE_VECTOR) array_push(&got, collapsed_text(w, xs.items[i]));
        }
        if (got.len) {
            array_free(out);
            *out = got;
        } else {
            array_free(&got);
        }
    }
}

// `(defn ^:private name "doc" {:attr} [params] body)`: the parts.
static void add_var(Walker *w, int form, int name_node, const char *kind, StrView parent, StrView name) {
    CljAnalysis *a = w->a;
    CljFileVar v;
    memset(&v, 0, sizeof v);
    v.name = name.len == 0 ? text_of(N(w, name_node)) : name;
    v.kind = kind;
    v.name_node = name_node;
    v.form = form;
    v.top = w->top;
    v.range = N(w, name_node)->range;
    v.form_range = N(w, form)->range;
    v.parent = parent;
    v.in_comment = w->comment > 0;
    v.other_platform = other_platform(w, form) || other_platform(w, name_node);
    v.declared_only = strcmp(kind, "declare") == 0;
    v.next_same = -1;
    const CljNode *nn = N(w, name_node);
    for (size_t i = 0; i < nn->meta.len; i++) {
        const int m = nn->meta.items[i];
        const CljNode *mn = N(w, m);
        if (mn->kind == CLJ_NODE_KEYWORD && eqc(name_of(mn), "private")) v.is_private = true;
        if (mn->kind == CLJ_NODE_MAP) {
            const Ints mk = kids_of(w, m);
            for (size_t q = 0; q + 1 < mk.len; q += 2) {
                if (N(w, mk.items[q])->kind == CLJ_NODE_KEYWORD && eqc(name_of(N(w, mk.items[q])), "private") &&
                    N(w, mk.items[q + 1])->kind == CLJ_NODE_BOOL && eqc(text_of(N(w, mk.items[q + 1])), "true")) {
                    v.is_private = true;
                }
            }
        }
    }
    if (strcmp(kind, "defn-") == 0) v.is_private = true;
    // Docstring and arglists.
    const Ints kids = kids_of(w, form);
    size_t p = 2;
    const bool is_def = strcmp(kind, "def") == 0;
    if (p < kids.len && N(w, struct_of(w, kids.items[p]))->kind == CLJ_NODE_STRING && !is_def) {
        if (p + 1 < kids.len || strcmp(kind, "defmulti") == 0) v.doc = name_of(N(w, kids.items[p]));
        p++;
    }
    if (is_def || strcmp(kind, "defonce") == 0) {
        if (kids.len == 4 && N(w, kids.items[2])->kind == CLJ_NODE_STRING) v.doc = name_of(N(w, kids.items[2]));
        if (kids.len >= 3) {
            // (def f (fn [x] ...)) reads as a function.
            const int init = kids.items[kids.len - 1];
            const Ints ik = kids_of(w, init);
            if (N(w, init)->kind == CLJ_NODE_LIST && ik.len && is_sym(N(w, ik.items[0])) &&
                (eqc(text_of(N(w, ik.items[0])), "fn") || eqc(text_of(N(w, ik.items[0])), "fn*"))) {
                size_t q = 1;
                if (q < ik.len && is_sym(N(w, ik.items[q]))) q++;
                arglists(w, ik, q, &v.arglists, &v.arities);
            }
        }
    }
    if (p < kids.len && N(w, kids.items[p])->kind == CLJ_NODE_MAP && !is_def && strcmp(kind, "defmulti") != 0) p++;
    if (strcmp(kind, "defn") == 0 || strcmp(kind, "defn-") == 0 || strcmp(kind, "defmacro") == 0 ||
        strcmp(kind, "definline") == 0)
        arglists(w, kids, p, &v.arglists, &v.arities);
    // {:arglists '([x])} in the attribute map wins, as in Clojure.
    for (size_t q = 2; q < kids.len && q < 4; q++) {
        if (N(w, kids.items[q])->kind == CLJ_NODE_MAP) arglists_meta(w, kids.items[q], &v.arglists);
    }
    for (size_t i = 0; i < nn->meta.len; i++) {
        if (N(w, nn->meta.items[i])->kind == CLJ_NODE_MAP) arglists_meta(w, nn->meta.items[i], &v.arglists);
    }
    const int idx = (int)a->vars.len;
    bool added = false;
    CljVarChain *chain = strmap_put(&a->var_index, v.name, &added);
    if (added) {
        chain->first = chain->last = idx;
    } else {
        a->vars.items[chain->last].next_same = idx;
        chain->last = idx;
    }
    array_push(&a->vars, v);
}

static bool var_exists(const Walker *w, StrView name) { return strmap_has(&w->a->var_index, name); }

static bool file_macro(const Walker *w, StrView name) {
    for (int k = clj_first_var_named(w->a, name); k >= 0; k = w->a->vars.items[k].next_same) {
        if (strcmp(w->a->vars.items[k].kind, "defmacro") == 0) return true;
    }
    return false;
}

static bool importer(StrView hn) {
    return sv_find(hn, SV_LIT("import"), 0) != SV_NPOS || sv_find(hn, SV_LIT("export"), 0) != SV_NPOS ||
           sv_find(hn, SV_LIT("alias"), 0) != SV_NPOS || sv_find(hn, SV_LIT("copy"), 0) != SV_NPOS;
}

static void importer_names(Walker *w, int k, Ints kids, int x) {
    const CljNode *xn = N(w, x);
    if (xn->kind == CLJ_NODE_SYMBOL && xn->ns.len) {
        add_var(w, k, x, "def-macro", SV_LIT(""), name_of(xn));
    } else if (xn->kind == CLJ_NODE_SYMBOL && xn->ns.len == 0 && x == kids.items[1]) {
        add_var(w, k, x, "def-macro", SV_LIT(""), SV_LIT(""));
    } else if (xn->kind == CLJ_NODE_VECTOR || xn->kind == CLJ_NODE_LIST) {
        // [ns a b] names a and b; [ns/a ns/b] names a and b too.
        const Ints vk = kids_of(w, x);
        for (size_t q = 0; q < vk.len; q++) {
            if (!is_sym(N(w, vk.items[q]))) continue;
            if (N(w, vk.items[q])->ns.len) add_var(w, k, vk.items[q], "def-macro", SV_LIT(""), name_of(N(w, vk.items[q])));
            else if (q > 0) add_var(w, k, vk.items[q], "def-macro", SV_LIT(""), SV_LIT(""));
        }
    } else if (xn->kind == CLJ_NODE_READ_COND_SPLICING || xn->kind == CLJ_NODE_READ_COND) {
        IntList bs = ARRAY_INIT;
        branches(w, x, &bs);
        for (size_t i = 0; i < bs.len; i++) importer_names(w, k, kids, bs.items[i]);
        array_free(&bs);
    }
}

static void def_importer(Walker *w, int k, Ints kids, const CljNode *h) {
    if (public_core(name_of(h))) return;
    for (size_t p = 1; p < kids.len; p++) importer_names(w, k, kids, kids.items[p]);
}

static void def_form(Walker *w, int k, Ints kids, StrView head, const CljNode *h) {
    CljAnalysis *a = w->a;
    if (kids.len < 2) return;
    // A head that is not clojure.core's: a library's macro, maybe.
    const bool foreign = !(h->ns.len == 0 || eqc(ns_of(h), "clojure.core")) || !public_core(name_of(h));
    const int name = struct_of(w, kids.items[1]);
    const bool named = is_sym(N(w, name)) && N(w, name)->ns.len == 0;
    if (eqc(head, "declare")) {
        for (size_t p = 1; p < kids.len; p++) {
            if (is_sym(N(w, kids.items[p]))) add_var(w, k, kids.items[p], "declare", SV_LIT(""), SV_LIT(""));
        }
        return;
    }
    if (!named) {
        // `(export-api ns/a ns/b)`: no plain name first, names all the same.
        if (w->top_level && foreign && importer(name_of(h))) def_importer(w, k, kids, h);
        return;
    }
    static const char *const simple[] = {"def", "defn", "defn-", "defmacro", "defonce", "definline", "defmulti",
                                         "defstruct", "deftest"};
    for (size_t i = 0; i < sizeof simple / sizeof simple[0]; i++) {
        if (eqc(head, simple[i])) {
            add_var(w, k, name, simple[i], SV_LIT(""), SV_LIT(""));
            return;
        }
    }
    const StrView name_text = text_of(N(w, name));
    if (eqc(head, "defprotocol")) {
        add_var(w, k, name, "defprotocol", SV_LIT(""), SV_LIT(""));
        for (size_t p = 2; p < kids.len; p++) {
            const Ints sig = kids_of(w, kids.items[p]);
            if (N(w, kids.items[p])->kind != CLJ_NODE_LIST || sig.len == 0 || !is_sym(N(w, sig.items[0]))) continue;
            add_var(w, kids.items[p], sig.items[0], "protocol-method", name_text, SV_LIT(""));
            for (size_t q = 1; q < sig.len; q++) {
                CljFileVar *v = &array_last(&a->vars);
                if (N(w, sig.items[q])->kind == CLJ_NODE_VECTOR) {
                    const StrView al = collapsed_text(w, sig.items[q]);
                    v = &array_last(&a->vars);
                    array_push(&v->arglists, al);
                }
                if (N(w, sig.items[q])->kind == CLJ_NODE_STRING) v->doc = name_of(N(w, sig.items[q]));
            }
        }
        return;
    }
    if (eqc(head, "defrecord") || eqc(head, "deftype") || eqc(head, "definterface")) {
        const char *kind = def_form_kind(head);
        add_var(w, k, name, kind, SV_LIT(""), SV_LIT(""));
        // ->Name (and map->Name): constructors the macro defines.
        if (!eqc(head, "definterface")) {
            add_var(w, k, name, "constructor", name_text, arena_cat3(&a->arena, SV_LIT("->"), name_text, SV_LIT("")));
            if (kids.len > 2 && N(w, kids.items[2])->kind == CLJ_NODE_VECTOR) {
                const StrView al = collapsed_text(w, kids.items[2]);
                const CljArity ar = arity_of(w, kids.items[2]);
                array_push(&array_last(&a->vars).arglists, al);
                array_push(&array_last(&a->vars).arities, ar);
            }
            if (eqc(head, "defrecord")) {
                add_var(w, k, name, "constructor", name_text,
                        arena_cat3(&a->arena, SV_LIT("map->"), name_text, SV_LIT("")));
                CljFileVar *v = &array_last(&a->vars);
                array_clear(&v->arglists);
                array_push(&v->arglists, SV_LIT("[m]"));
                array_clear(&v->arities);
                const CljArity one = {1, false};
                array_push(&v->arities, one);
            }
        }
        return;
    }
    // A library's def-macro (`defroutes`, `defstate`, `s/defn`): a head
    // whose name starts with "def" and a symbol after it.
    if (head.len == 0 || !def_form_kind(head)) {
        const StrView hn = name_of(h);
        if (sv_starts_with(hn, SV_LIT("def")) && !eqc(hn, "default") && !eqc(hn, "defer") && !eqc(hn, "deftype*") &&
            !eqc(hn, "defmethod")) {
            add_var(w, k, name, "def-macro", SV_LIT(""), SV_LIT(""));
            return;
        }
    }
    // At the top level, an unknown macro given a new name first
    // (`(copy-var name other/name)`) defines it; one given qualified
    // names (`(import-vars [ns a b])`, `(export-api ns/a)`) defines theirs.
    if (w->top_level && foreign && (!var_exists(w, name_of(h)) || file_macro(w, name_of(h)))) {
        if (importer(name_of(h))) {
            def_importer(w, k, kids, h);
            return;
        }
        if (!var_exists(w, name_text) && !public_core(name_text) && h->ns.len != 0) {
            add_var(w, k, name, "def-macro", SV_LIT(""), SV_LIT(""));
        } else if (!var_exists(w, name_text) && !public_core(name_text) && !strmap_has(&a->refers, name_of(h))) {
            add_var(w, k, name, "def-macro", SV_LIT(""), SV_LIT(""));
        }
    }
}

static void defs(Walker *w, int k) {
    const CljNode *n = N(w, k);
    if (n->kind == CLJ_NODE_QUOTE || n->kind == CLJ_NODE_SYNTAX_QUOTE) return;
    if (n->kind == CLJ_NODE_LIST) {
        const Ints kids = kids_of(w, k);
        if (kids.len && is_sym(N(w, kids.items[0]))) {
            const CljNode *h = N(w, kids.items[0]);
            const StrView head = h->ns.len == 0 || eqc(ns_of(h), "clojure.core") ? name_of(h) : SV_LIT("");
            const bool comment = eqc(head, "comment");
            if (comment) w->comment++;
            def_form(w, k, kids, head, h);
            // A top-level do's forms are top-level forms too.
            const bool saved = w->top_level;
            w->top_level = saved && eqc(head, "do");
            for (size_t i = 0; i < kids.len; i++) defs(w, kids.items[i]);
            w->top_level = saved;
            if (comment) w->comment--;
            return;
        }
    }
    // A top-level #?(...)'s branches are top-level forms too.
    const bool saved = w->top_level;
    w->top_level = saved && (n->kind == CLJ_NODE_READ_COND || n->kind == CLJ_NODE_READ_COND_SPLICING);
    for (size_t i = 0; i < n->kids.len; i++) defs(w, n->kids.items[i]);
    w->top_level = saved;
}

// Every definition in the file, wherever it is (a def inside a defn is
// interned when the defn is compiled).
static void definitions(Walker *w) {
    for (size_t k = 0; k < w->r->top.len; k++) {
        w->top = (int)k;
        w->comment = 0;
        w->top_level = true;
        defs(w, w->r->top.items[k]);
    }
    w->top_level = false;
    w->top = -1;
    w->comment = 0;
}

// --- scopes ------------------------------------------------------------------------

static void push_scope(Walker *w) {
    StrMap m;
    strmap_init(&m, sizeof(int));
    array_push(&w->scopes, m);
}

static void pop_scope(Walker *w) {
    if (!w->scopes.len) return;
    strmap_free(&array_last(&w->scopes));
    w->scopes.len--;
}

static void scope_set(Walker *w, StrView name, int value) {
    if (!w->scopes.len) push_scope(w);
    *(int *)strmap_put(&array_last(&w->scopes), name, NULL) = value;
}

static CljOccurrence new_occ(void) {
    CljOccurrence o;
    memset(&o, 0, sizeof o);
    o.node = -1;
    o.target = CLJ_TARGET_UNRESOLVED;
    o.binding = -1;
    o.var = -1;
    o.checked = true;
    o.top = -1;
    return o;
}

static int bind(Walker *w, int node, const char *kind, CljRange scope, bool soft) {
    CljAnalysis *a = w->a;
    const CljNode *n = N(w, node);
    CljBinding b;
    memset(&b, 0, sizeof b);
    b.name = text_of(n);
    b.node = node;
    b.range = n->range;
    b.scope = scope;
    b.kind = kind;
    b.soft = soft;
    b.exempt = n->text.len && n->text.ptr[0] == '_';
    const int idx = (int)a->bindings.len;
    array_push(&a->bindings, b);
    if (!w->scopes.len) push_scope(w);
    scope_set(w, text_of(n), idx);
    // The binding position is an occurrence too (for highlights, rename).
    CljOccurrence o = new_occ();
    o.text = text_of(n);
    o.node = node;
    o.range = n->range;
    o.target = CLJ_TARGET_LOCAL;
    o.binding = idx;
    o.is_definition = true;
    o.top = w->top;
    o.checked = false;
    array_push(&a->occs, o);
    return idx;
}

static int lookup(const Walker *w, StrView name) {
    for (size_t k = w->scopes.len; k-- > 0;) {
        const int *v = strmap_get(&w->scopes.items[k], name);
        if (v) return *v;
    }
    return -1;  // -2 is &form/&env
}

static void form(Walker *w, int k);

// A binding whose name is not the node's whole text (`:keys [a/b]`).
static int bind_name(Walker *w, int node, StrView name, const char *kind, CljRange scope) {
    CljAnalysis *a = w->a;
    const int idx = bind(w, node, kind, scope, false);
    a->bindings.items[idx].name = name;
    array_last(&a->occs).text = name;
    strmap_remove(&array_last(&w->scopes), text_of(N(w, node)), NULL);
    scope_set(w, name, idx);
    return idx;
}

// A binding form: a symbol, or a vector/map destructuring.
static void destructure(Walker *w, int k, const char *kind, CljRange scope, bool exempt) {
    CljAnalysis *a = w->a;
    const CljNode *n = N(w, k);
    switch (n->kind) {
        case CLJ_NODE_SYMBOL: {
            if (eqc(text_of(n), "&") || n->ns.len) return;
            const int b = bind(w, k, kind, scope, false);
            if (exempt) a->bindings.items[b].exempt = true;
            return;
        }
        case CLJ_NODE_VECTOR: {
            const Ints kids = kids_of(w, k);
            for (size_t p = 0; p < kids.len; p++) {
                const CljNode *x = N(w, kids.items[p]);
                if (x->kind == CLJ_NODE_KEYWORD && eqc(name_of(x), "as") && p + 1 < kids.len) {
                    destructure(w, kids.items[++p], kind, scope, exempt);
                    continue;
                }
                destructure(w, kids.items[p], kind, scope, exempt);
            }
            return;
        }
        case CLJ_NODE_MAP: {
            const Ints kids = kids_of(w, k);
            int or_map = -1;
            for (size_t p = 0; p + 1 < kids.len; p += 2) {
                const CljNode *key = N(w, kids.items[p]);
                const int val = kids.items[p + 1];
                if (key->kind == CLJ_NODE_KEYWORD) {
                    const StrView kn = name_of(key);
                    if (eqc(kn, "keys") || eqc(kn, "strs") || eqc(kn, "syms")) {
                        const Ints xs = kids_of(w, val);
                        for (size_t i = 0; i < xs.len; i++) {
                            const int x = xs.items[i];
                            const CljNode *xn = N(w, x);
                            if (xn->kind != CLJ_NODE_SYMBOL && xn->kind != CLJ_NODE_KEYWORD) continue;
                            // :keys [a/b] binds b; the binding is the symbol's name part.
                            const int idx = bind_name(w, x, name_of(xn), kind, scope);
                            a->bindings.items[idx].destructured_key = true;
                            if (exempt) a->bindings.items[idx].exempt = true;
                        }
                        continue;
                    }
                    if (eqc(kn, "as")) {
                        destructure(w, val, kind, scope, exempt);
                        continue;
                    }
                    if (eqc(kn, "or")) {
                        or_map = val;
                        continue;
                    }
                }
                // {name :key}: the key is a binding form, the value a lookup key.
                destructure(w, kids.items[p], kind, scope, exempt);
                form(w, val);
            }
            if (or_map >= 0) {
                const Ints ok = kids_of(w, or_map);
                for (size_t p = 0; p + 1 < ok.len; p += 2) form(w, ok.items[p + 1]);
            }
            return;
        }
        case CLJ_NODE_READ_COND:
        case CLJ_NODE_READ_COND_SPLICING: {
            IntList bs = ARRAY_INIT;
            branches(w, k, &bs);
            for (size_t i = 0; i < bs.len; i++) destructure(w, bs.items[i], kind, scope, exempt);
            array_free(&bs);
            return;
        }
        default: return;
    }
}

// --- resolution ----------------------------------------------------------------------

static bool looks_like_class(StrView s) {
    if (s.len == 0) return false;
    if (s.ptr[0] >= 'A' && s.ptr[0] <= 'Z') return true;
    const size_t dot = sv_rfind_char(s, '.');
    return dot != SV_NPOS && dot + 1 < s.len && s.ptr[dot + 1] >= 'A' && s.ptr[dot + 1] <= 'Z';
}

static bool project_has_ns(const CljProject *project, StrView ns) {
    return project && strmap_has(&project->ns_paths, ns);
}

static bool known_namespace(const Walker *w, StrView ns) {
    const CljAnalysis *a = w->a;
    if (sv_eq(ns, a->ns_name) || eqc(ns, "clojure.core")) return true;
    if (has_namespace_vars(ns)) return true;
    for (size_t i = 0; i < a->reqs.len; i++) {
        if (sv_eq(a->reqs.items[i].ns, ns)) return true;
    }
    return project_has_ns(a->project, ns);
}

// A var `name` in namespace `ns`, wherever it is known.
static void resolve_in(Walker *w, StrView ns, StrView name, CljOccurrence *o) {
    const CljAnalysis *a = w->a;
    o->ns = ns;
    o->name = name;
    if (sv_eq(ns, a->ns_name)) {
        const int v = clj_first_var_named(a, name);
        if (v >= 0) {
            o->target = CLJ_TARGET_FILE_VAR;
            o->var = v;
            return;
        }
    }
    if (has_namespace_vars(ns) || eqc(ns, "clojure.core")) {
        const CljCoreName *v = clj_lsp_core_var(ns, name);
        o->target = v ? CLJ_TARGET_CORE_VAR : CLJ_TARGET_UNRESOLVED;
        if (v && v->is_private) o->not_public = true;
        return;
    }
    if (project_has_ns(a->project, ns)) {
        for (size_t i = 0; i < a->project->vars.len; i++) {
            const CljProjectVar *v = &a->project->vars.items[i];
            if (sv_eq(str_view(&v->ns), ns) && sv_eq(str_view(&v->name), name)) {
                o->target = CLJ_TARGET_PROJECT_VAR;
                return;
            }
        }
        o->target = CLJ_TARGET_UNRESOLVED;
        return;
    }
    o->target = CLJ_TARGET_OTHER_VAR;
}

static bool core_visible(const CljAnalysis *a, StrView text) {
    return !set_has(&a->core_excluded, text) && (!a->core_only || set_has(&a->core_only_names, text));
}

static void resolve(Walker *w, const CljNode *n, CljOccurrence *o) {
    CljAnalysis *a = w->a;
    const StrView text = text_of(n);
    if (eqc(text, "&") || eqc(text, "_")) {
        o->target = CLJ_TARGET_SPECIAL;
        return;
    }
    if (n->ns.len == 0 && is_special_form(text) && lookup(w, text) == -1) {
        o->target = clj_lsp_core_var(SV_LIT(""), text) ? CLJ_TARGET_CORE_VAR : CLJ_TARGET_SPECIAL;
        o->ns = SV_LIT("");
        o->name = text;
        return;
    }
    if (n->ns.len) {
        const StrView ns = ns_of(n);
        const StrView *al = clj_map_view(&a->aliases, ns);
        if (al) {
            resolve_in(w, *al, name_of(n), o);
            return;
        }
        if (known_namespace(w, ns)) {
            resolve_in(w, ns, name_of(n), o);
            return;
        }
        if (looks_like_class(ns) || eqc(ns, "js")) {
            o->target = CLJ_TARGET_CLASS;
            o->ns = ns;
            return;
        }
        o->target = CLJ_TARGET_UNRESOLVED;
        o->alias_unknown = true;
        o->ns = ns;
        o->name = name_of(n);
        return;
    }
    const int b = lookup(w, text);
    if (b == -2) {  // &form, &env
        o->target = CLJ_TARGET_SPECIAL;
        return;
    }
    if (b >= 0) {
        o->target = CLJ_TARGET_LOCAL;
        o->binding = b;
        return;
    }
    const char first = text.len ? text.ptr[0] : '\0';
    if (first == '%' && (w->fn_literal > 0 || (eqc(text, "%") && w->fn > 0))) {
        o->target = CLJ_TARGET_SPECIAL;
        return;
    }
    int fv = clj_first_var_named(a, text);
    if (fv >= 0 && !other_platform(w, o->node)) {
        // From JVM code, a name only a :cljs branch defines is not defined.
        int here = -1;
        for (int k = fv; k >= 0; k = a->vars.items[k].next_same) {
            if (!a->vars.items[k].other_platform) {
                here = k;
                break;
            }
        }
        fv = here;
    }
    if (fv >= 0) {
        // Above its first definition, a name the file takes over from
        // clojure.core (or a referred namespace) still means that one.
        int first_top = -1;
        for (int k = clj_first_var_named(a, text); k >= 0; k = a->vars.items[k].next_same) {
            const CljFileVar *v = &a->vars.items[k];
            if (!v->in_comment && !v->other_platform && (first_top < 0 || v->top < first_top)) first_top = v->top;
        }
        const bool earlier_meaning = first_top > w->top && w->top >= 0 &&
                                     ((core_visible(a, text) && public_core(text)) || strmap_has(&a->refers, text) ||
                                      looks_like_class(text));  // java.lang's classes are imported everywhere
        if (!earlier_meaning) {
            o->target = CLJ_TARGET_FILE_VAR;
            o->var = fv;
            o->ns = a->ns_name;
            o->name = text;
            return;
        }
    }
    const StrView *rf = clj_map_view(&a->refers, text);
    if (rf) {
        resolve_in(w, *rf, text, o);
        if (o->target == CLJ_TARGET_UNRESOLVED) o->target = CLJ_TARGET_OTHER_VAR;
        return;
    }
    const StrView *rn = clj_map_view(&a->renames, text);
    if (rn) {
        resolve_in(w, SV_LIT("clojure.core"), *rn, o);
        return;
    }
    if (clj_lsp_core_var(SV_LIT(""), text)) {
        o->target = CLJ_TARGET_CORE_VAR;
        o->ns = SV_LIT("");
        o->name = text;
        return;
    }
    if (core_visible(a, text) && public_core(text)) {
        o->target = CLJ_TARGET_CORE_VAR;
        o->ns = SV_LIT("clojure.core");
        o->name = text;
        return;
    }
    // Java interop: a class, Class., .method, .-field
    const char last = text.len ? text.ptr[text.len - 1] : '\0';
    if (looks_like_class(text) || first == '.' || last == '.' || set_has(&a->imports, text) ||
        sv_find_char(text, '.', 0) != SV_NPOS) {
        o->target = CLJ_TARGET_CLASS;
        o->ns = text;
        return;
    }
    size_t *order = clj_sorted(&a->refer_all);
    for (size_t i = 0; i < strmap_len(&a->refer_all); i++) {
        const StrView ns = strmap_key_at(&a->refer_all, order[i]);
        resolve_in(w, ns, text, o);
        if (o->target != CLJ_TARGET_UNRESOLVED) {
            if (o->target == CLJ_TARGET_OTHER_VAR && !strmap_has(&a->refers, text)) o->ns = ns;
            free(order);
            return;
        }
    }
    free(order);
    o->target = CLJ_TARGET_UNRESOLVED;
    o->name = text;
}

static void symbol(Walker *w, int k) {
    CljAnalysis *a = w->a;
    const CljNode *n = N(w, k);
    if (w->quote > 0) return;
    CljOccurrence o = new_occ();
    o.text = text_of(n);
    o.node = k;
    o.range = n->range;
    o.top = w->top;
    o.in_comment = w->comment > 0;
    o.checked = checked_here(w) && !other_platform(w, k);
    resolve(w, n, &o);
    if (o.target == CLJ_TARGET_LOCAL) a->bindings.items[o.binding].uses++;
    if (o.target == CLJ_TARGET_FILE_VAR) a->vars.items[o.var].uses++;
    array_push(&a->occs, o);
}

// clojure.core's own source defines its forms: they are still its forms.
static bool core_source(const Walker *w) { return eqc(w->a->ns_name, "clojure.core"); }

// What an occurrence's head names: a clojure.core form this walk knows,
// or "" for anything else.
static StrView core_head(Walker *w, int head) {
    const CljAnalysis *a = w->a;
    const CljNode *h = N(w, head);
    if (!is_sym(h)) return SV_LIT("");
    if (h->ns.len) {
        const StrView *al = clj_map_view(&a->aliases, ns_of(h));
        const StrView ns = al ? *al : ns_of(h);
        return eqc(ns, "clojure.core") ? name_of(h) : SV_LIT("");
    }
    const StrView t = text_of(h);
    // A special form at the head of a list is the special form, even
    // with a local of that name in scope (the compiler checks first).
    if (clj_lsp_core_var(SV_LIT(""), t)) return t;
    if (lookup(w, t) != -1) return SV_LIT("");
    if (core_source(w) && clj_lsp_core_var(SV_LIT("clojure.core"), t)) return t;
    if (eqc(t, "fn*") || eqc(t, "let*") || eqc(t, "loop*") || eqc(t, "letfn*")) return t;
    if (var_exists(w, t)) return SV_LIT("");
    if (strmap_has(&a->refers, t)) return SV_LIT("");
    const StrView *rn = clj_map_view(&a->renames, t);
    if (rn) return *rn;
    if (set_has(&a->core_excluded, t)) return SV_LIT("");
    if (public_core(t)) return t;
    return SV_LIT("");
}

// --- the walk ----------------------------------------------------------------------

static void list(Walker *w, int k);

static void form(Walker *w, int k) {
    CljAnalysis *a = w->a;
    const CljNode *n = N(w, k);
    switch (n->kind) {
        case CLJ_NODE_SYMBOL: symbol(w, k); return;
        case CLJ_NODE_KEYWORD: array_push(&a->keywords, k); return;
        case CLJ_NODE_LIST: list(w, k); return;
        case CLJ_NODE_QUOTE:
            w->quote++;
            for (size_t i = 0; i < n->kids.len; i++) form(w, n->kids.items[i]);
            w->quote--;
            return;
        case CLJ_NODE_SYNTAX_QUOTE:
            w->syntax_quote++;
            for (size_t i = 0; i < n->kids.len; i++) form(w, n->kids.items[i]);
            w->syntax_quote--;
            return;
        case CLJ_NODE_UNQUOTE:
        case CLJ_NODE_UNQUOTE_SPLICING: {
            // ~ unwraps one level of syntax-quote (`(`(~'~x)) keeps one).
            const int sq = w->syntax_quote;
            const int q = w->quote;
            if (w->syntax_quote > 0) w->syntax_quote--;
            if (w->syntax_quote == 0) w->quote = 0;
            for (size_t i = 0; i < n->kids.len; i++) form(w, n->kids.items[i]);
            w->syntax_quote = sq;
            w->quote = q;
            return;
        }
        case CLJ_NODE_FN:
            // #(f %) is a list read as a fn's body.
            push_scope(w);
            w->fn_literal++;
            w->fn++;
            list(w, k);
            w->fn--;
            w->fn_literal--;
            pop_scope(w);
            return;
        case CLJ_NODE_READ_COND:
        case CLJ_NODE_READ_COND_SPLICING: {
            const Platform saved = w->platform;
            for (size_t p = 0; p + 1 < n->kids.len; p += 2) {
                const CljNode *f = N(w, n->kids.items[p]);
                if (f->kind == CLJ_NODE_KEYWORD) {
                    const StrView fname = name_of(f);
                    if (eqc(fname, "cljs")) w->platform = PLATFORM_CLJS;
                    else if (eqc(fname, "clj") || eqc(fname, "default") || eqc(fname, "bb"))
                        w->platform = saved == PLATFORM_CLJS ? PLATFORM_CLJS : PLATFORM_CLJ;
                    else w->platform = PLATFORM_CLJS;  // :cljr, :lpy, ...: not checked
                }
                if (n->kind == CLJ_NODE_READ_COND_SPLICING) {
                    const CljNode *b = N(w, n->kids.items[p + 1]);
                    for (size_t x = 0; x < b->kids.len; x++) form(w, b->kids.items[x]);
                } else {
                    form(w, n->kids.items[p + 1]);
                }
            }
            w->platform = saved;
            return;
        }
        case CLJ_NODE_VAR: {
            // #'ns/name may name a private var: the vocabulary has only
            // the public ones.
            const size_t first = a->occs.len;
            for (size_t i = 0; i < n->kids.len; i++) form(w, n->kids.items[i]);
            for (size_t q = first; q < a->occs.len; q++) {
                CljOccurrence *o = &a->occs.items[q];
                if (o->target == CLJ_TARGET_UNRESOLVED && !o->alias_unknown && o->ns.len) o->checked = false;
                o->not_public = false;
            }
            return;
        }
        case CLJ_NODE_READ_EVAL: return;
        case CLJ_NODE_VECTOR:
        case CLJ_NODE_MAP:
        case CLJ_NODE_SET: {
            // A collection literal's metadata is evaluated with it.
            for (size_t i = 0; i < n->meta.len; i++) {
                if (N(w, n->meta.items[i])->kind == CLJ_NODE_MAP) form(w, n->meta.items[i]);
            }
            const Ints kids = kids_of(w, k);
            for (size_t i = 0; i < kids.len; i++) form(w, kids.items[i]);
            return;
        }
        default: {
            const Ints kids = kids_of(w, k);
            for (size_t i = 0; i < kids.len; i++) form(w, kids.items[i]);
            return;
        }
    }
}

// A call: argument count for the checks, after a threading macro's insert.
static void call(Walker *w, int lst, Ints kids, int inserted) {
    CljAnalysis *a = w->a;
    if (kids.len == 0 || !is_sym(N(w, kids.items[0]))) return;
    // The head's occurrence is the last one recorded for that node.
    for (size_t k = a->occs.len; k-- > 0;) {
        if (a->occs.items[k].node == kids.items[0]) {
            const CljCall c = {lst, (int)k, (int)kids.len - 1 + inserted, checked_here(w)};
            array_push(&a->calls, c);
            return;
        }
    }
}

static bool maybe_macro(const Walker *w, const CljOccurrence *o) {
    const CljAnalysis *a = w->a;
    switch (o->target) {
        case CLJ_TARGET_UNRESOLVED:
        case CLJ_TARGET_OTHER_VAR: return true;
        case CLJ_TARGET_FILE_VAR: {
            const char *kind = a->vars.items[o->var].kind;
            return strcmp(kind, "defmacro") == 0 || strcmp(kind, "def-macro") == 0;
        }
        case CLJ_TARGET_PROJECT_VAR:
            if (a->project) {
                for (size_t i = 0; i < a->project->vars.len; i++) {
                    const CljProjectVar *v = &a->project->vars.items[i];
                    if (sv_eq(str_view(&v->ns), o->ns) && sv_eq(str_view(&v->name), o->name))
                        return strcmp(v->kind, "macro") == 0;
                }
            }
            return true;
        default: return false;
    }
}

// An unknown macro's vectors: the names it may bind.
static void soft_collect(Walker *w, Ints kids, int x) {
    CljAnalysis *a = w->a;
    const CljNode *n = N(w, x);
    if (n->kind == CLJ_NODE_SYMBOL) {
        const StrView t = text_of(n);
        if (n->ns.len == 0 && !eqc(t, "&") && lookup(w, t) < 0 && !var_exists(w, t) && !public_core(t) &&
            !clj_lsp_core_var(SV_LIT(""), t)) {
            const int b = bind(w, x, "macro", N(w, kids.items[0])->range, true);
            a->bindings.items[b].soft = true;
            a->occs.len--;  // not a definition site we know
        }
        return;
    }
    if (n->kind == CLJ_NODE_VECTOR || n->kind == CLJ_NODE_MAP) {
        const Ints ys = kids_of(w, x);
        for (size_t i = 0; i < ys.len; i++) soft_collect(w, kids, ys.items[i]);
    }
}

static void soft_bind(Walker *w, Ints kids) {
    for (size_t p = 1; p < kids.len; p++) {
        if (N(w, kids.items[p])->kind == CLJ_NODE_VECTOR) soft_collect(w, kids, kids.items[p]);
    }
}

static bool special(Walker *w, int k, Ints kids, StrView core, int inserted);

static void list(Walker *w, int k) {
    CljAnalysis *a = w->a;
    const Ints kids = kids_of(w, k);
    const int inserted = w->insert;
    w->insert = 0;
    if (kids.len == 0) return;
    if (k == a->ns_form) return;  // read by walk_namespace(); evaluated before the file's own names exist
    const int h = kids.items[0];
    if (!is_sym(N(w, h))) {
        for (size_t i = 0; i < kids.len; i++) form(w, kids.items[i]);
        return;
    }
    const StrView core = w->quote == 0 ? core_head(w, h) : SV_LIT("");
    const StrView ht = text_of(N(w, h));
    // (catch Class e body) in a library's try macro binds e all the same.
    if (w->quote == 0 && w->syntax_quote == 0 && core.len == 0 && eqc(ht, "catch") && lookup(w, SV_LIT("catch")) == -1 &&
        !var_exists(w, SV_LIT("catch")) && kids.len >= 3 && is_sym(N(w, kids.items[2]))) {
        symbol(w, h);
        array_last(&a->occs).target = CLJ_TARGET_SPECIAL;
        form(w, kids.items[1]);
        push_scope(w);
        bind(w, kids.items[2], "catch", N(w, k)->range, false);
        for (size_t p = 3; p < kids.len; p++) form(w, kids.items[p]);
        pop_scope(w);
        return;
    }
    // clojure.test's `is` knows (thrown? C body) and (thrown-with-msg? C re body).
    if (w->quote == 0 && core.len == 0 && (eqc(ht, "thrown?") || eqc(ht, "thrown-with-msg?")) && lookup(w, ht) == -1 &&
        !var_exists(w, ht)) {
        symbol(w, h);
        array_last(&a->occs).target = CLJ_TARGET_SPECIAL;
        for (size_t p = 1; p < kids.len; p++) form(w, kids.items[p]);
        return;
    }
    if (w->quote == 0 && w->syntax_quote == 0 && special(w, k, kids, core, inserted)) return;
    // A call.
    symbol(w, h);
    CljOccurrence none = new_occ();
    const CljOccurrence *head = a->occs.len ? &array_last(&a->occs) : &none;
    const bool macro = maybe_macro(w, head);
    if (macro && w->quote == 0) {
        w->unknown++;
        push_scope(w);
        soft_bind(w, kids);
        for (size_t p = 1; p < kids.len; p++) form(w, kids.items[p]);
        pop_scope(w);
        w->unknown--;
    } else {
        for (size_t p = 1; p < kids.len; p++) form(w, kids.items[p]);
    }
    if (w->quote == 0 && w->syntax_quote == 0) call(w, k, kids, inserted);
}

// --- clojure.core's forms ------------------------------------------------------------

// A def's name: an occurrence that is the definition.
static void definition(Walker *w, int name) {
    CljAnalysis *a = w->a;
    const CljNode *n = N(w, name);
    CljOccurrence o = new_occ();
    o.text = text_of(n);
    o.node = name;
    o.range = n->range;
    o.top = w->top;
    o.is_definition = true;
    o.checked = false;
    o.ns = a->ns_name;
    o.name = text_of(n);
    // The var this defines: the one recorded for this node.
    for (size_t k = 0; k < a->vars.len; k++) {
        if (a->vars.items[k].name_node == name && sv_eq(a->vars.items[k].name, text_of(n))) {
            o.target = CLJ_TARGET_FILE_VAR;
            o.var = (int)k;
            break;
        }
    }
    array_push(&a->occs, o);
}

static void arity(Walker *w, int frm, Ints kids, size_t p, bool macro, const char *kind) {
    push_scope(w);
    const CljRange scope = N(w, frm)->range;
    if (macro) {
        // &form and &env: every macro has them.
        scope_set(w, SV_LIT("&form"), -2);
        scope_set(w, SV_LIT("&env"), -2);
    }
    destructure(w, kids.items[p], kind, scope, strcmp(kind, "impl") == 0);
    for (size_t q = p + 1; q < kids.len; q++) form(w, kids.items[q]);
    pop_scope(w);
}

// [params] body, or ([params] body)+ -- from kids[p].
static void fn_tail(Walker *w, int frm, Ints kids, size_t p, bool macro, const char *kind) {
    const int saved_fn = w->fn;
    w->fn++;
    if (p < kids.len && N(w, struct_of(w, kids.items[p]))->kind == CLJ_NODE_VECTOR) {
        arity(w, frm, kids, p, macro, kind);
    } else {
        for (; p < kids.len; p++) {
            const int ar_node = struct_of(w, kids.items[p]);
            const Ints ar = kids_of(w, ar_node);
            if (N(w, ar_node)->kind == CLJ_NODE_LIST && ar.len && N(w, struct_of(w, ar.items[0]))->kind == CLJ_NODE_VECTOR) {
                // Every branch's arity, when they differ by platform.
                if (ar_node != kids.items[p]) {
                    IntList bs = ARRAY_INIT;
                    branches(w, kids.items[p], &bs);
                    for (size_t i = 0; i < bs.len; i++) {
                        const int b = bs.items[i];
                        const Ints bk = kids_of(w, b);
                        if (N(w, b)->kind == CLJ_NODE_LIST && bk.len) arity(w, b, bk, 0, macro, kind);
                    }
                    array_free(&bs);
                } else {
                    arity(w, kids.items[p], ar, 0, macro, kind);
                }
            } else if (N(w, ar_node)->kind == CLJ_NODE_MAP) {
                form(w, kids.items[p]);  // a trailing attr-map
            } else {
                shape(w, kids.items[p], "fn-shape",
                      param_message(w, kids.items[p]));
                form(w, kids.items[p]);
            }
        }
    }
    w->fn = saved_fn;
}

// Protocol/interface implementations: (method [this args] body), with
// names (protocols, classes) between them.
static void impls(Walker *w, Ints in, size_t from) {
    CljAnalysis *a = w->a;
    IntList kids = ARRAY_INIT;
    for (size_t p = 0; p < from && p < in.len; p++) array_push(&kids, in.items[p]);
    for (size_t p = from; p < in.len; p++) {
        if (N(w, in.items[p])->kind == CLJ_NODE_READ_COND) {
            branches(w, in.items[p], &kids);
        } else {
            array_push(&kids, in.items[p]);
        }
    }
    for (size_t p = from; p < kids.len; p++) {
        const int kp = kids.items[p];
        const CljNode *x = N(w, kp);
        if (x->kind == CLJ_NODE_SYMBOL) {
            symbol(w, kp);
            CljOccurrence *o = &array_last(&a->occs);
            if (o->target == CLJ_TARGET_UNRESOLVED) o->target = CLJ_TARGET_CLASS;
            continue;
        }
        if (x->kind == CLJ_NODE_KEYWORD) {  // deftype options: :load-ns true
            if (p + 1 < kids.len) p++;
            continue;
        }
        const Ints mk = kids_of(w, kp);
        if (x->kind != CLJ_NODE_LIST || mk.len == 0) {
            form(w, kp);
            continue;
        }
        // (Class/forName "[B") names a type: a method has a parameter
        // vector (or arities) after its name.
        {
            const int second = mk.len > 1 ? struct_of(w, mk.items[1]) : -1;
            bool method = false;
            if (second >= 0) {
                if (N(w, second)->kind == CLJ_NODE_VECTOR) {
                    method = true;
                } else if (N(w, second)->kind == CLJ_NODE_LIST) {
                    const Ints sk = kids_of(w, second);
                    method = sk.len && N(w, struct_of(w, sk.items[0]))->kind == CLJ_NODE_VECTOR;
                }
            }
            if (!method) {
                form(w, kp);
                continue;
            }
        }
        // The method name is the protocol's: an occurrence of its var when it is this file's.
        if (is_sym(N(w, mk.items[0]))) {
            const int v = clj_first_var_named(a, text_of(N(w, mk.items[0])));
            if (v >= 0 && strcmp(a->vars.items[v].kind, "protocol-method") == 0) {
                CljOccurrence o = new_occ();
                o.text = text_of(N(w, mk.items[0]));
                o.node = mk.items[0];
                o.range = N(w, mk.items[0])->range;
                o.target = CLJ_TARGET_FILE_VAR;
                o.var = v;
                o.top = w->top;
                o.checked = false;
                array_push(&a->occs, o);
                a->vars.items[v].uses++;
            }
        }
        push_scope(w);
        fn_tail(w, kp, mk, 1, false, "impl");
        pop_scope(w);
    }
    array_free(&kids);
}

// for/doseq bindings: name coll pairs, and :let/:when/:while.
static void comprehension(Walker *w, int vec, CljRange scope, StrView core) {
    const Ints bv = kids_of(w, vec);
    if (bv.len % 2 != 0)
        shape(w, vec, "binding-shape",
              arena_cat3(&w->a->arena, core, SV_LIT(" requires an even number of forms in binding vector"), SV_LIT("")));
    for (size_t p = 0; p + 1 < bv.len; p += 2) {
        const CljNode *x = N(w, bv.items[p]);
        if (x->kind == CLJ_NODE_KEYWORD) {
            if (eqc(name_of(x), "let")) {
                const Ints lv = kids_of(w, bv.items[p + 1]);
                for (size_t q = 0; q + 1 < lv.len; q += 2) {
                    form(w, lv.items[q + 1]);
                    destructure(w, lv.items[q], "let", scope, false);
                }
            } else {
                form(w, bv.items[p + 1]);  // :when, :while
            }
            continue;
        }
        form(w, bv.items[p + 1]);
        destructure(w, bv.items[p], "for", scope, false);
    }
}

static bool any_of(StrView s, const char *const *names, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (eqc(s, names[i])) return true;
    }
    return false;
}

#define ANY_OF(s, ...) any_of((s), (const char *const[]){__VA_ARGS__}, \
                              sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *))

static void forms_from(Walker *w, Ints kids, size_t from) {
    for (size_t p = from; p < kids.len; p++) form(w, kids.items[p]);
}

// Marks the occurrences since `first` as reached through `var`.
static void var_reach(CljAnalysis *a, size_t first) {
    for (size_t q = first; q < a->occs.len; q++) {
        CljOccurrence *o = &a->occs.items[q];
        if (o->target == CLJ_TARGET_UNRESOLVED && !o->alias_unknown && o->ns.len) o->checked = false;
        o->not_public = false;  // (var ns/private) is how a private var is reached
    }
}

static bool special(Walker *w, int k, Ints kids, StrView core, int inserted) {
    CljAnalysis *a = w->a;
    if (core.len == 0) return false;
    const int h = kids.items[0];
    const size_t n = kids.len;
    if (eqc(core, "quote")) {
        symbol(w, h);
        w->quote++;
        forms_from(w, kids, 1);
        w->quote--;
        return true;
    }
    if (eqc(core, "comment")) {
        symbol(w, h);
        array_push(&a->comment_forms, k);
        w->comment++;
        forms_from(w, kids, 1);
        w->comment--;
        return true;
    }
    if (ANY_OF(core, "ns", "gen-class", "gen-interface")) {
        symbol(w, h);
        return true;
    }
    if (ANY_OF(core, "def", "defonce")) {
        symbol(w, h);
        if (eqc(core, "def")) {
            if (n < 2) shape(w, k, "def-shape", SV_LIT("Too few arguments to def"));
            else if (n > 4) shape(w, k, "def-shape", SV_LIT("Too many arguments to def"));
        }
        if (n >= 2 && is_sym(N(w, struct_of(w, kids.items[1])))) definition(w, struct_of(w, kids.items[1]));
        if (w->fn > 0 && w->comment == 0 && w->unknown == 0)
            shape_sev(w, k, "inline-def", SV_LIT("`def` inside a function body redefines a var each call -- use `let`"),
                      CLJ_LSP_WARNING);
        forms_from(w, kids, 2);
        return true;
    }
    if (ANY_OF(core, "defn", "defn-", "defmacro", "definline")) {
        symbol(w, h);
        if (n < 2 || !is_sym(N(w, struct_of(w, kids.items[1])))) {
            if (n >= 2) shape(w, kids.items[1], "defn-shape", arena_cat3(&a->arena, SV_LIT("First argument to "), core, SV_LIT(" must be a symbol")));
            return true;
        }
        definition(w, struct_of(w, kids.items[1]));
        size_t p = 2;
        if (p < n && N(w, struct_of(w, kids.items[p]))->kind == CLJ_NODE_STRING) {
            // A string after the params is a body, not the docstring.
            p++;
        }
        if (p < n && N(w, struct_of(w, kids.items[p]))->kind == CLJ_NODE_MAP) {
            form(w, kids.items[p]);
            p++;
        }
        if (p >= n) {
            shape(w, kids.items[1], "defn-shape", SV_LIT("Parameter declaration missing"));
            return true;
        }
        fn_tail(w, k, kids, p, eqc(core, "defmacro"), "param");
        return true;
    }
    if (ANY_OF(core, "fn", "fn*", "bound-fn")) {
        symbol(w, h);
        push_scope(w);
        size_t p = 1;
        if (p < n && is_sym(N(w, kids.items[p]))) {
            const int b = bind(w, kids.items[p], "fn-name", N(w, k)->range, false);
            a->bindings.items[b].exempt = true;
            p++;
        }
        if (p >= n) {
            shape(w, k, "fn-shape", SV_LIT("Parameter declaration missing"));
        } else if (N(w, struct_of(w, kids.items[p]))->kind != CLJ_NODE_VECTOR &&
                   N(w, struct_of(w, kids.items[p]))->kind != CLJ_NODE_LIST) {
            shape(w, kids.items[p], "fn-shape",
                  param_message(w, kids.items[p]));
        } else {
            fn_tail(w, k, kids, p, false, "param");
        }
        pop_scope(w);
        return true;
    }
    if (ANY_OF(core, "let", "loop", "let*", "loop*", "with-open", "with-local-vars", "dotimes", "when-let", "if-let",
               "when-some", "if-some", "when-first", "with-redefs", "binding")) {
        symbol(w, h);
        const bool binds_locals = !eqc(core, "with-redefs") && !eqc(core, "binding");
        if (n < 2 || N(w, struct_of(w, kids.items[1]))->kind != CLJ_NODE_VECTOR) {
            shape(w, n < 2 ? k : kids.items[1], "binding-shape", arena_cat3(&a->arena, core, SV_LIT(" requires a vector for its binding"), SV_LIT("")));
            forms_from(w, kids, 1);
            return true;
        }
        // A #? binding vector: every platform's bindings are in scope (for
        // the analysis; the checks below look at the JVM's).
        const int sv = struct_of(w, kids.items[1]);
        const Ints svk = kids_of(w, sv);
        IntList bv = ARRAY_INIT;
        for (size_t i = 0; i < svk.len; i++) array_push(&bv, svk.items[i]);
        if (N(w, kids.items[1])->kind == CLJ_NODE_READ_COND) {
            IntList bs = ARRAY_INIT;
            branches(w, kids.items[1], &bs);
            for (size_t i = 0; i < bs.len; i++) {
                const int b = bs.items[i];
                if (b == sv || N(w, b)->kind != CLJ_NODE_VECTOR) continue;
                const Ints bk = kids_of(w, b);
                for (size_t x = 0; x < bk.len; x++) array_push(&bv, bk.items[x]);
            }
            array_free(&bs);
        }
        if (svk.len % 2 != 0) {
            shape(w, kids.items[1], "binding-shape",
                  arena_cat3(&a->arena, core, SV_LIT(" requires an even number of forms in binding vector"), SV_LIT("")));
        }
        const bool one_pair = ANY_OF(core, "when-let", "if-let", "when-some", "if-some", "when-first", "dotimes");
        if (one_pair && svk.len != 2 && svk.len % 2 == 0) {
            shape(w, kids.items[1], "binding-shape", arena_cat3(&a->arena, core, SV_LIT(" requires exactly 2 forms in binding vector"), SV_LIT("")));
        }
        if ((eqc(core, "if-let") || eqc(core, "if-some")) && (n < 3 || n > 4)) {
            shape(w, k, "if-shape", arena_cat3(&a->arena, n < 3 ? SV_LIT("Too few arguments to ") : SV_LIT("Too many arguments to "), core, SV_LIT("")));
        }
        push_scope(w);
        const CljRange scope = N(w, k)->range;
        for (size_t p = 0; p + 1 < bv.len; p += 2) {
            form(w, bv.items[p + 1]);
            if (binds_locals) {
                destructure(w, bv.items[p], eqc(core, "loop") || eqc(core, "loop*") ? "loop" : "let", scope, false);
            } else {
                form(w, bv.items[p]);  // binding / with-redefs: the names are vars
            }
        }
        array_free(&bv);
        // if-let's else branch does not see the binding; close enough to walk it inside.
        forms_from(w, kids, 2);
        pop_scope(w);
        return true;
    }
    if (ANY_OF(core, "letfn", "letfn*")) {
        symbol(w, h);
        push_scope(w);
        if (n >= 2) {
            const Ints fns = kids_of(w, kids.items[1]);
            for (size_t i = 0; i < fns.len; i++) {
                const Ints fk = kids_of(w, fns.items[i]);
                if (fk.len && is_sym(N(w, fk.items[0]))) bind(w, fk.items[0], "letfn", N(w, k)->range, false);
            }
            for (size_t i = 0; i < fns.len; i++) {
                const Ints fk = kids_of(w, fns.items[i]);
                if (fk.len >= 2) {
                    push_scope(w);
                    fn_tail(w, fns.items[i], fk, 1, false, "param");
                    pop_scope(w);
                }
            }
        }
        forms_from(w, kids, 2);
        pop_scope(w);
        return true;
    }
    if (ANY_OF(core, "for", "doseq")) {
        symbol(w, h);
        if (n < 2 || N(w, kids.items[1])->kind != CLJ_NODE_VECTOR) {
            shape(w, n < 2 ? k : kids.items[1], "binding-shape", arena_cat3(&a->arena, core, SV_LIT(" requires a vector for its binding"), SV_LIT("")));
            forms_from(w, kids, 1);
            return true;
        }
        push_scope(w);
        comprehension(w, kids.items[1], N(w, k)->range, core);
        forms_from(w, kids, 2);
        pop_scope(w);
        return true;
    }
    if (eqc(core, "if")) {
        symbol(w, h);
        if (n < 3) shape(w, k, "if-shape", SV_LIT("Too few arguments to if"));
        else if (n > 4) shape(w, k, "if-shape", SV_LIT("Too many arguments to if"));
        forms_from(w, kids, 1);
        return true;
    }
    if (eqc(core, "case")) {
        symbol(w, h);
        if (n >= 2) form(w, kids.items[1]);
        CljViews seen = ARRAY_INIT;
        for (size_t p = 2; p < n; p += 2) {
            if (p + 1 >= n) {  // the default
                form(w, kids.items[p]);
                break;
            }
            // Test constants are not evaluated: a list is a set of alternatives.
            Ints tests;
            if (N(w, kids.items[p])->kind == CLJ_NODE_LIST) {
                tests = kids_of(w, kids.items[p]);
            } else {
                tests.items = &kids.items[p];
                tests.len = 1;
            }
            for (size_t i = 0; i < tests.len; i++) {
                const int t = tests.items[i];
                const StrView key = node_text(a, t);
                bool dup = false;
                for (size_t s = 0; s < seen.len; s++) {
                    if (sv_eq(seen.items[s], key)) dup = true;
                }
                if (dup) shape(w, t, "duplicate-case-test", arena_cat3(&a->arena, SV_LIT("Duplicate case test constant: "), key, SV_LIT("")));
                array_push(&seen, key);
                if (N(w, t)->kind == CLJ_NODE_KEYWORD) array_push(&a->keywords, t);
            }
            form(w, kids.items[p + 1]);
        }
        array_free(&seen);
        return true;
    }
    if (eqc(core, "try")) {
        symbol(w, h);
        // A catch clause may sit in a reader conditional.
        IntList clauses = ARRAY_INIT;
        for (size_t p = 1; p < n; p++) {
            if (N(w, kids.items[p])->kind == CLJ_NODE_READ_COND || N(w, kids.items[p])->kind == CLJ_NODE_READ_COND_SPLICING) {
                bool catches = false;
                IntList bs = ARRAY_INIT;
                branches(w, kids.items[p], &bs);
                for (size_t i = 0; i < bs.len; i++) {
                    const int b = bs.items[i];
                    const Ints bk = kids_of(w, b);
                    if (N(w, b)->kind == CLJ_NODE_LIST && bk.len && is_sym(N(w, bk.items[0])) &&
                        (eqc(text_of(N(w, bk.items[0])), "catch") || eqc(text_of(N(w, bk.items[0])), "finally")))
                        catches = true;
                }
                if (catches) {
                    for (size_t i = 0; i < bs.len; i++) array_push(&clauses, bs.items[i]);
                    array_free(&bs);
                    continue;
                }
                array_free(&bs);
            }
            array_push(&clauses, kids.items[p]);
        }
        for (size_t p = 0; p < clauses.len; p++) {
            const int c = clauses.items[p];
            const Ints ck = kids_of(w, c);
            if (N(w, c)->kind == CLJ_NODE_LIST && ck.len && is_sym(N(w, ck.items[0])) &&
                (eqc(text_of(N(w, ck.items[0])), "catch") || eqc(text_of(N(w, ck.items[0])), "finally"))) {
                symbol(w, ck.items[0]);
                array_last(&a->occs).target = CLJ_TARGET_SPECIAL;
                if (eqc(text_of(N(w, ck.items[0])), "catch")) {
                    if (ck.len > 1) form(w, ck.items[1]);  // the class
                    push_scope(w);
                    if (ck.len > 2 && is_sym(N(w, ck.items[2]))) bind(w, ck.items[2], "catch", N(w, c)->range, false);
                    forms_from(w, ck, 3);
                    pop_scope(w);
                } else {
                    forms_from(w, ck, 1);
                }
                continue;
            }
            form(w, c);
        }
        array_free(&clauses);
        return true;
    }
    if (ANY_OF(core, "areduce", "amap")) {
        // (areduce a idx ret init expr), (amap a idx ret expr)
        symbol(w, h);
        if (n >= 2) form(w, kids.items[1]);
        push_scope(w);
        const CljRange scope = N(w, k)->range;
        const bool areduce = eqc(core, "areduce");
        if (n >= 3 && is_sym(N(w, kids.items[2]))) bind(w, kids.items[2], "let", scope, false);
        if (areduce && n >= 5) form(w, kids.items[4]);
        if (n >= 4 && is_sym(N(w, kids.items[3]))) bind(w, kids.items[3], "let", scope, false);
        forms_from(w, kids, areduce ? 5 : 4);
        pop_scope(w);
        return true;
    }
    if (eqc(core, "as->")) {
        symbol(w, h);
        // As a step of a threading form, the expression is implicit.
        const size_t name_at = inserted > 0 ? 1 : 2;
        if (inserted == 0 && n >= 2) form(w, kids.items[1]);
        push_scope(w);
        if (n > name_at && is_sym(N(w, kids.items[name_at]))) {
            const int b = bind(w, kids.items[name_at], "let", N(w, k)->range, false);
            a->bindings.items[b].exempt = true;
        }
        forms_from(w, kids, name_at + 1);
        pop_scope(w);
        return true;
    }
    if (ANY_OF(core, "->", "->>", "some->", "some->>", "doto", "cond->", "cond->>")) {
        symbol(w, h);
        // A step of another threading form gets its expression from it:
        // (-> x (cond-> test (assoc :k v))).
        const size_t first_step = inserted > 0 ? 1 : 2;
        if (inserted == 0 && n >= 2) form(w, kids.items[1]);
        const bool cond = eqc(core, "cond->") || eqc(core, "cond->>");
        for (size_t p = first_step; p < n; p++) {
            if (cond && (p - first_step) % 2 == 0) {  // a test
                form(w, kids.items[p]);
                continue;
            }
            const CljNode *step = N(w, kids.items[p]);
            if (step->kind == CLJ_NODE_SYMBOL) {
                // (-> x f) is (f x)
                symbol(w, kids.items[p]);
                const CljCall c = {kids.items[p], (int)a->occs.len - 1, 1, checked_here(w)};
                array_push(&a->calls, c);
                continue;
            }
            if (step->kind == CLJ_NODE_LIST) w->insert = 1;
            form(w, kids.items[p]);
            w->insert = 0;
        }
        return true;
    }
    if (eqc(core, "proxy-super")) {
        symbol(w, h);
        forms_from(w, kids, 2);  // the first is a method name
        return true;
    }
    if (eqc(core, "var")) {
        symbol(w, h);
        const size_t first = a->occs.len;
        forms_from(w, kids, 1);
        var_reach(a, first);
        return true;
    }
    if (ANY_OF(core, ".", "..", "new", "set!")) {
        symbol(w, h);
        // (. obj method args), (.. obj (m1) m2), (new Class args)
        const bool dot = eqc(core, "."), dotdot = eqc(core, ".."), is_new = eqc(core, "new"), set = eqc(core, "set!");
        for (size_t p = 1; p < n; p++) {
            const CljNode *x = N(w, kids.items[p]);
            // The member name: (. obj member args), and every symbol of (.. obj m1 m2).
            if (x->kind == CLJ_NODE_SYMBOL && ((dot && p == 2) || (dotdot && p >= 2))) continue;
            if (p == 1 && is_new) {
                symbol(w, kids.items[p]);
                array_last(&a->occs).target = CLJ_TARGET_CLASS;
                continue;
            }
            if (x->kind == CLJ_NODE_LIST && !set && (p == 2 || dotdot)) {  // (. obj (method args))
                forms_from(w, kids_of(w, kids.items[p]), 1);
                continue;
            }
            form(w, kids.items[p]);
        }
        return true;
    }
    if (ANY_OF(core, "defprotocol", "definterface")) {
        symbol(w, h);
        if (n >= 2 && is_sym(N(w, struct_of(w, kids.items[1])))) definition(w, struct_of(w, kids.items[1]));
        for (size_t p = 2; p < n; p++) {
            const Ints sig = kids_of(w, kids.items[p]);
            if (N(w, kids.items[p])->kind == CLJ_NODE_LIST && sig.len && is_sym(N(w, sig.items[0])) &&
                eqc(core, "defprotocol")) {
                definition(w, sig.items[0]);
            }
        }
        return true;
    }
    if (ANY_OF(core, "defrecord", "deftype")) {
        symbol(w, h);
        if (n >= 2 && is_sym(N(w, struct_of(w, kids.items[1])))) definition(w, struct_of(w, kids.items[1]));
        push_scope(w);
        if (n >= 3 && (N(w, kids.items[2])->kind == CLJ_NODE_VECTOR || N(w, kids.items[2])->kind == CLJ_NODE_READ_COND)) {
            IntList fields = ARRAY_INIT;
            if (N(w, kids.items[2])->kind == CLJ_NODE_READ_COND) {
                IntList bs = ARRAY_INIT;
                branches(w, kids.items[2], &bs);
                for (size_t i = 0; i < bs.len; i++) {
                    const Ints fk = kids_of(w, bs.items[i]);
                    for (size_t x = 0; x < fk.len; x++) array_push(&fields, fk.items[x]);
                }
                array_free(&bs);
            } else {
                const Ints fk = kids_of(w, kids.items[2]);
                for (size_t x = 0; x < fk.len; x++) array_push(&fields, fk.items[x]);
            }
            // A field may be a #? of its own (`#?(:clj ^:volatile-mutable root :cljs ^:mutable root)`).
            IntList flat = ARRAY_INIT;
            for (size_t i = 0; i < fields.len; i++) {
                if (N(w, fields.items[i])->kind == CLJ_NODE_READ_COND) {
                    branches(w, fields.items[i], &flat);
                } else {
                    array_push(&flat, fields.items[i]);
                }
            }
            for (size_t i = 0; i < flat.len; i++) {
                if (!is_sym(N(w, flat.items[i]))) continue;
                const int b = bind(w, flat.items[i], "field", N(w, k)->range, false);
                a->bindings.items[b].exempt = true;
            }
            array_free(&fields);
            array_free(&flat);
        }
        impls(w, kids, 3);
        pop_scope(w);
        return true;
    }
    if (ANY_OF(core, "reify", "extend-type", "extend-protocol", "specify", "specify!")) {
        symbol(w, h);
        const bool reify = eqc(core, "reify");
        if (!reify && n >= 2) form(w, kids.items[1]);
        impls(w, kids, reify ? 1 : 2);
        return true;
    }
    if (eqc(core, "proxy")) {
        symbol(w, h);
        if (n >= 2) form(w, kids.items[1]);
        if (n >= 3) form(w, kids.items[2]);
        push_scope(w);
        // Every proxy method has an implicit `this`.
        for (size_t p = 3; p < n; p++) {
            const Ints mk = kids_of(w, kids.items[p]);
            if (N(w, kids.items[p])->kind != CLJ_NODE_LIST || mk.len == 0) {
                form(w, kids.items[p]);
                continue;
            }
            push_scope(w);
            scope_set(w, SV_LIT("this"), -2);
            fn_tail(w, kids.items[p], mk, 1, false, "impl");
            pop_scope(w);
        }
        pop_scope(w);
        return true;
    }
    if (eqc(core, "defmulti")) {
        symbol(w, h);
        if (n >= 2 && is_sym(N(w, struct_of(w, kids.items[1])))) definition(w, struct_of(w, kids.items[1]));
        forms_from(w, kids, 2);
        return true;
    }
    if (eqc(core, "defmethod")) {
        symbol(w, h);
        if (n >= 2) form(w, kids.items[1]);
        if (n >= 3) form(w, kids.items[2]);
        if (n >= 4) {
            push_scope(w);
            size_t p = 3;
            if (is_sym(N(w, kids.items[p]))) {
                bind(w, kids.items[p], "fn-name", N(w, k)->range, false);
                array_last(&a->bindings).exempt = true;
                p++;
            }
            if (p < n) fn_tail(w, k, kids, p, false, "impl");
            pop_scope(w);
        }
        return true;
    }
    if (eqc(core, "declare")) {
        symbol(w, h);
        for (size_t p = 1; p < n; p++) {
            if (is_sym(N(w, kids.items[p]))) definition(w, kids.items[p]);
        }
        return true;
    }
    if (eqc(core, "deftest")) {
        symbol(w, h);
        if (n >= 2 && is_sym(N(w, struct_of(w, kids.items[1])))) definition(w, struct_of(w, kids.items[1]));
        forms_from(w, kids, 2);
        return true;
    }
    if (eqc(core, "defstruct")) {
        symbol(w, h);
        if (n >= 2 && is_sym(N(w, struct_of(w, kids.items[1])))) definition(w, struct_of(w, kids.items[1]));
        return true;
    }
    return false;
}

// --- the analysis ------------------------------------------------------------------

void clj_analyze(CljAnalysis *a, const StrView *lines, size_t count, StrView path, const CljProject *project) {
    memset(a, 0, sizeof *a);
    arena_init(&a->arena);
    a->lines = lines;
    a->line_count = count;
    a->path = path;
    a->ext = clj_extension(&a->arena, path);
    a->project = project;
    a->ns_name = SV_LIT("user");
    a->ns_form = -1;
    a->ns_name_node = -1;
    a->clj_checks = true;
    strmap_init(&a->aliases, sizeof(StrView));
    strmap_init(&a->refers, sizeof(StrView));
    strmap_init(&a->renames, sizeof(StrView));
    strmap_init(&a->refer_all, 1);
    strmap_init(&a->core_excluded, 1);
    strmap_init(&a->core_only_names, 1);
    strmap_init(&a->imports, 1);
    strmap_init(&a->var_index, sizeof(CljVarChain));
    a->read = clj_read(lines, count, true);

    Walker w;
    memset(&w, 0, sizeof w);
    w.a = a;
    w.r = &a->read;
    w.top = -1;
    walk_namespace(&w);
    definitions(&w);
    const Platform p = eqc(a->ext, "cljs") ? PLATFORM_CLJS : eqc(a->ext, "cljc") ? PLATFORM_BOTH : PLATFORM_CLJ;
    for (size_t k = 0; k < a->read.top.len; k++) {
        w.top = (int)k;
        w.platform = p;
        form(&w, a->read.top.items[k]);
    }
    while (w.scopes.len) pop_scope(&w);
    array_free(&w.scopes);

    // The name checks need a file that is its own context: not one `load`ed
    // into another namespace, not Clojure's own sources (clojure.core is
    // bootstrapped from Java), not a Leiningen project.clj.
    if (a->has_in_ns) a->clj_checks = false;
    if (has_namespace_vars(a->ns_name) || eqc(a->ns_name, "clojure.core")) {
        a->clj_checks = false;
        a->own_vocab_ns = true;
    }
    {
        const size_t slash = sv_rfind_char(path, '/');
        const StrView base = sv_tail(path, slash == SV_NPOS ? 0 : slash + 1);
        if (eqc(base, "project.clj") || sv_starts_with(base, SV_LIT("data_readers."))) a->clj_checks = false;
        // A file holding only maps and vectors (cljfmt's indent tables) is read as data.
        if (a->ns_form < 0 && a->read.top.len) {
            bool data = true;
            for (size_t i = 0; i < a->read.top.len; i++) {
                const CljNodeKind k = clj_at(&a->read, a->read.top.items[i])->kind;
                if (k != CLJ_NODE_MAP && k != CLJ_NODE_VECTOR && k != CLJ_NODE_SET) data = false;
            }
            if (data) a->clj_checks = false;
        }
    }
    for (size_t i = 0; i < strmap_len(&a->refer_all); i++) {
        const StrView ns = strmap_key_at(&a->refer_all, i);
        if (!has_namespace_vars(ns) && !project_has_ns(project, ns)) a->clj_checks = false;
    }
}

void clj_analysis_free(CljAnalysis *a) {
    for (size_t i = 0; i < a->vars.len; i++) {
        array_free(&a->vars.items[i].arglists);
        array_free(&a->vars.items[i].arities);
    }
    for (size_t i = 0; i < a->reqs.len; i++) array_free(&a->reqs.items[i].refer_nodes);
    array_free(&a->vars);
    array_free(&a->reqs);
    array_free(&a->bindings);
    array_free(&a->occs);
    array_free(&a->calls);
    array_free(&a->shape);
    array_free(&a->keywords);
    array_free(&a->comment_forms);
    strmap_free(&a->aliases);
    strmap_free(&a->refers);
    strmap_free(&a->renames);
    strmap_free(&a->refer_all);
    strmap_free(&a->core_excluded);
    strmap_free(&a->core_only_names);
    strmap_free(&a->imports);
    strmap_free(&a->var_index);
    clj_read_result_free(&a->read);
    arena_free(&a->arena);
}

int clj_occurrence_at(const CljAnalysis *a, int line, int col) {
    int best = -1;
    for (size_t k = 0; k < a->occs.len; k++) {
        if (clj_range_touches(a->occs.items[k].range, line, col)) {
            best = (int)k;
            if (clj_range_contains(a->occs.items[k].range, line, col)) return best;
        }
    }
    return best;
}

int clj_list_at(const CljAnalysis *a, int line, int col) {
    int best = -1;
    Str text = STR_INIT;
    for (size_t k = 0; k < a->read.nodes.len; k++) {
        const CljNode *n = &a->read.nodes.items[k];
        if (n->kind != CLJ_NODE_LIST && n->kind != CLJ_NODE_FN) continue;
        // An unclosed list (typing at the end of the file) contains its end too.
        bool at_open_end = false;
        if (line == n->range.end_line && col == n->range.end_col) {
            str_clear(&text);
            clj_node_text(a, (int)k, &text);
            at_open_end = (text.len ? text.ptr[text.len - 1] : '\0') != ')';
        }
        if ((!clj_range_contains(n->range, line, col) && !at_open_end) || (line == n->range.line && col == n->range.col))
            continue;
        if (best < 0 || contains_range(a->read.nodes.items[best].range, n->range)) best = (int)k;
    }
    str_free(&text);
    return best;
}

CljNodeIndices clj_locals_at(const CljAnalysis *a, int line, int col) {
    CljNodeIndices out = ARRAY_INIT;
    for (size_t k = a->bindings.len; k-- > 0;) {
        const CljBinding *b = &a->bindings.items[k];
        if (b->soft) continue;
        if (!clj_range_contains(b->scope, line, col)) continue;
        const CljRange here = {line, col, line, col};
        const CljRange end = {b->range.end_line, b->range.end_col, 0, 0};
        if (clj_before(here, end)) continue;
        bool shadowed = false;
        for (size_t i = 0; i < out.len; i++) {
            if (sv_eq(a->bindings.items[out.items[i]].name, b->name)) shadowed = true;
        }
        if (!shadowed) array_push(&out, (int)k);
    }
    return out;
}
