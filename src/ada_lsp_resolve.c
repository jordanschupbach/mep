#include "ada_lsp_resolve.h"
#include "base/sort.h"

Analyzer ada_analyzer(Arena *arena, IndexedWorkspace *w, const IndexedDocument *doc) {
    Analyzer a = {.arena = arena, .doc = doc};
    if (doc) arena_push(arena, &a.files, doc->decls);
    size_t *order = strmap_sorted_order(&w->files);
    for (size_t i = 0; i < strmap_len(&w->files); i++) {
        FileDecls *f = *(FileDecls **)strmap_value_at(&w->files, order[i]);
        if (doc && doc->real.len && sv_eq(f->real, doc->real)) continue;
        arena_push(arena, &a.files, f);
    }
    free(order);
    arena_push(arena, &a.files, w->standard);
    return a;
}
Refs named(Analyzer *x, StrView lname) {
    Refs refs = {0};
    for (size_t j = 0; j < x->files.len; j++) {
        const FileDecls *f = x->files.items[j];
        const DeclIds *ids = strmap_get(&f->by_name, lname);
        if (ids)
            for (size_t i = 0; i < ids->len; i++)
                arena_push(x->arena, &refs, ((Ref){f, ids->items[i]}));
    }
    return refs;
}
const Frame *frame_at(Analyzer *x, size_t tok) {
    const Frame *best = NULL;
    if (x->doc)
        for (size_t i = 0; i < x->doc->frames.len; i++) {
            const Frame *f = &x->doc->frames.items[i];
            if (tok >= f->s && tok <= f->e && (!best || f->s >= best->s)) best = f;
        }
    return best;
}
const Local *local_at(Analyzer *x, size_t tok, StrView lname) {
    const Local *best = NULL;
    if (x->doc)
        for (size_t i = 0; i < x->doc->locals.len; i++) {
            const Local *l = &x->doc->locals.items[i];
            if (sv_eq(l->lname, lname) && tok >= l->scope_s && tok <= l->scope_e &&
                (!best || l->scope_s >= best->scope_s))
                best = l;
        }
    return best;
}
bool visible(Analyzer *x, const FileDecls *f, const Decl *d) {
    if (!d->in_private) return true;
    if (!x->doc) return false;
    if (f == x->doc->decls) return true;
    StrView u = x->doc->decls->unit;
    return u.len &&
           (sv_eq(u, f->unit) || (u.len > f->unit.len && u.ptr[f->unit.len] == '.' && sv_starts_with(u, f->unit)));
}
static StrView qualify_in(Analyzer *x, StrView t, Ref r);
static StrView profile_key(Analyzer *x, const Decl *d, size_t start) {
    Str key = {0};
    for (size_t i = start; i < d->params.len; i++) {
        str_append(&key, ada_nominal(x->arena, d->params.items[i].type));
        str_push(&key, ';');
    }
    str_append_cstr(&key, "->");
    str_append(&key, ada_nominal(x->arena, d->type));
    return indexed_take(x->arena, &key);
}
static bool insert(StrMap *m, StrView key) {
    bool added;
    strmap_put(m, key, &added);
    return added;
}
typedef struct {
    int nargs;
    StrView first;
} Call;
static int score(const Decl *d, Call c) {
    int required = 0;
    for (size_t i = 0; i < d->params.len; i++)
        if (!d->params.items[i].def.len) required++;
    int s = !ada_subprogram_kind(d->kind) || (c.nargs >= required && c.nargs <= (int)d->params.len) ? 2 : 0;
    return s + (c.first.len && sv_eq(d->first, c.first));
}
static int compare_calls(const void *a, const void *b, void *ctx) {
    Call c = *(Call *)ctx;
    return score(decl_of(*(const Ref *)b), c) - score(decl_of(*(const Ref *)a), c);
}
void rank(Refs *refs, int nargs, StrView first) {
    if (nargs < 0 && !first.len) return;
    Call c = {nargs, first};
    sort_stable(refs->items, refs->len, sizeof(Ref), compare_calls, &c);
}
static Resolved resolve_name(Analyzer *x, int k) {
    StrView w = word(x, k);
    size_t tok = tok_of(x, k);
    const Local *l = local_at(x, tok, w);
    if (l) return (Resolved){.local = l, .type = l->type};
    Refs nested = {0}, specs = {0}, bodies = {0}, refs = named(x, w);
    for (size_t i = 0; i < refs.len; i++) {
        Ref r = refs.items[i];
        const Decl *d = decl_of(r);
        if (d->member) continue;
        bool inside = false;
        if (x->doc && r.file == x->doc->decls)
            for (size_t j = 0; j < x->doc->frames.len; j++) {
                const Frame *f = &x->doc->frames.items[j];
                if (tok >= f->s && tok <= f->e && sv_eq(f->key, d->container)) {
                    inside = true;
                    break;
                }
            }
        Refs *dest = inside ? &nested : d->body ? &bodies : &specs;
        arena_push(x->arena, dest, r);
    }
    return (Resolved){.decls = nested.len ? nested : specs.len ? specs : bodies};
}

static int match_open(Analyzer *x, int close) {
    const StrView c = raw(x, close);
    const StrView o = sv_eq_cstr(c, ")") ? SV_LIT("(") : SV_LIT("[");
    int depth = 0;
    for (int k = close; k >= 0 && close - k < 4000; k--) {
        if (sv_eq(raw(x, k), c)) depth++;
        if (sv_eq(raw(x, k), o) && --depth == 0) return k;
    }
    return -1;
}

static int match_close(Analyzer *x, int open) {
    const StrView o = raw(x, open);
    const StrView c = sv_eq_cstr(o, "(") ? SV_LIT(")") : SV_LIT("]");
    int depth = 0;
    for (int k = open; k < count_sig(x) && k - open < 4000; k++) {
        if (sv_eq(raw(x, k), o)) depth++;
        if (sv_eq(raw(x, k), c) && --depth == 0) return k;
    }
    return -1;
}

StrView package_key(Analyzer *x, StrView dotted, int depth) {
    if (!dotted.len || depth > 8) return SV_LIT("");
    const StrView last = ada_last_segment(dotted);
    {
        Refs list = named(x, last);
        for (size_t i = 0; i < list.len; i++) {
            Ref r = list.items[i];
            const Decl *d = decl_of(r);
            if (!ada_package_kind(d->kind)) continue;
            const StrView k = ada_key(x->arena, d);
            if (!(sv_eq(k, dotted) || sv_ends_with(k, indexed_concat(x->arena, SV_LIT("."), dotted)))) continue;
            if (d->kind == DK_INSTANCE && d->type.len) {
                const StrView g = package_key(x, indexed_lower(x->arena, d->type), depth + 1);
                if (g.len) return g;
            }
            return k;
        }
    }
    return SV_LIT("");
}

static int type_rank(const Decl *d) {
    // Prefer the declaration that knows the most: a full view over a private one.
    if (sv_eq_cstr(d->def, "private")) return 1;
    return 0;
}

static bool find_type(Analyzer *x, StrView name_in, Ref *out) {
    if (!name_in.len) return false;
    StrView name = name_in;
    if (sv_starts_with(name, SV_LIT("standard."))) name = sv_tail(name, 9);
    const StrView last = ada_last_segment(name);
    const StrView pre = ada_prefix(name);
    StrView pkg = {0};
    if (pre.len) pkg = package_key(x, pre, 0);
    bool found = false;
    {
        Refs list = named(x, last);
        for (size_t i = 0; i < list.len; i++) {
            Ref r = list.items[i];
            const Decl *d = decl_of(r);
            if (!ada_type_kind(d->kind) || d->member || d->body) continue;
            if (pkg.len && !sv_eq(d->container, pkg)) continue;
            if (!found || type_rank(d) < type_rank(decl_of(*out))) {
                *out = r;
                found = true;
            }
        }
    }
    if (!found && pkg.len) return find_type(x, last, out);
    return found;
}

static bool base_type(Analyzer *x, StrView name, Ref *out, int depth) {
    if (depth > 10) return false;
    Ref r = {0};
    if (!find_type(x, name, &r)) return false;
    const Decl *d = decl_of(r);
    if (d->kind == DK_SUBTYPE && d->type.len) {
        const StrView t = ada_nominal(x->arena, d->type);
        if (!sv_eq(t, name) && base_type(x, qualify_in(x, t, r), out, depth + 1)) return true;
    }
    if (sv_eq_cstr(d->def, "access") && d->designated.len) {
        const StrView t = ada_nominal(x->arena, d->designated);
        if (base_type(x, qualify_in(x, t, r), out, depth + 1)) return true;
    }
    *out = r;
    return true;
}

static StrView qualify_in(Analyzer *x, StrView t, Ref r) {
    if (sv_find_char(t, '.', 0) != SV_NPOS || (!decl_of(r)->container.len)) return t;
    // An unqualified name: prefer the one declared beside `r`.
    {
        Refs list = named(x, t);
        for (size_t i = 0; i < list.len; i++) {
            Ref c = list.items[i];
            if (ada_type_kind(decl_of(c)->kind) && sv_eq(decl_of(c)->container, decl_of(r)->container) &&
                !decl_of(c)->member) {
                return indexed_concat(x->arena, indexed_concat(x->arena, decl_of(r)->container, SV_LIT(".")), t);
            }
        }
    }
    return t;
}

static StrView element_of(Analyzer *x, StrView type) {
    Ref r = {0};
    if (!base_type(x, ada_nominal(x->arena, type), &r, 0)) return SV_LIT("");
    if (sv_eq_cstr(decl_of(r)->def, "array")) return decl_of(r)->element;
    return SV_LIT("");
}

static Refs views(Analyzer *x, Ref r) {
    Refs out = {0};
    {
        Refs list = named(x, decl_of(r)->lname);
        for (size_t i = 0; i < list.len; i++) {
            Ref c = list.items[i];
            if (ada_type_kind(decl_of(c)->kind) && sv_eq(decl_of(c)->container, decl_of(r)->container) &&
                !decl_of(c)->member)
                arena_push(x->arena, &out, c);
        }
    }
    return out;
}

// Walk private and full views together. Derived operations hide parent
// operations with the same profile, excluding the receiver parameter.
Refs members_of_type(Analyzer *x, StrView name) {
    Refs out = {0};
    IndexedStrings queue = {0};
    StrMap types, names;
    strmap_init(&types, 1);
    strmap_init(&names, 1);
    arena_push(x->arena, &queue, name);
    bool tagged = false;
    for (size_t at = 0; at < queue.len && strmap_len(&types) < 24; at++) {
        Ref r;
        if (!base_type(x, queue.items[at], &r, 0)) continue;
        const Decl *base = decl_of(r);
        StrView key = ada_key(x->arena, base);
        if (!insert(&types, key)) continue;
        Refs all = views(x, r);
        for (size_t i = 0; i < all.len; i++) {
            Ref v = all.items[i];
            const Decl *d = decl_of(v);
            tagged = tagged || d->tagged || d->parent.len;
            if (d->parent.len) {
                StrView parent = qualify_in(x, ada_nominal(x->arena, d->parent), v);
                arena_push(x->arena, &queue, parent);
            }
        }
        bool methods = tagged || sv_eq_cstr(base->def, "task") || sv_eq_cstr(base->def, "protected") ||
                       sv_eq_cstr(base->def, "interface");
        for (int pass = 0; pass <= (int)methods; pass++) {
            for (size_t j = 0; j < x->files.len; j++) {
                const FileDecls *f = x->files.items[j];
                DeclIds *ids = pass ? strmap_get(&f->by_first, base->lname) : strmap_get(&f->by_container, key);
                if (!ids) continue;
                for (size_t i = 0; i < ids->len; i++) {
                    Ref ref = {f, ids->items[i]};
                    const Decl *d = decl_of(ref);
                    if (pass ? !sv_eq(d->container, base->container) : (!d->member || d->body)) continue;
                    if (!visible(x, f, d)) continue;
                    StrView profile = pass ? profile_key(x, d, 1) : SV_LIT("c");
                    if (insert(&names, indexed_concat(x->arena, d->lname, SV_LIT("/"), profile)))
                        arena_push(x->arena, &out, ref);
                }
            }
        }
    }
    strmap_free(&names);
    strmap_free(&types);
    return out;
}
Refs members_of_package(Analyzer *x, StrView key) {
    Refs out = {0};
    StrMap seen;
    strmap_init(&seen, 1);
    for (size_t j = 0; j < x->files.len; j++) {
        const FileDecls *f = x->files.items[j];
        DeclIds *ids = strmap_get(&f->by_container, key);
        if (!ids) continue;
        for (size_t i = 0; i < ids->len; i++) {
            Ref r = {f, ids->items[i]};
            const Decl *d = decl_of(r);
            if (d->body || d->member || !visible(x, f, d)) continue;
            if (ada_type_kind(d->kind) && !insert(&seen, d->lname)) continue;
            arena_push(x->arena, &out, r);
        }
    }
    strmap_free(&seen);
    return out;
}
Refs members_of(Analyzer *x, Ty ty) {
    if (ty.pkg.len) return members_of_package(x, ty.pkg);
    return ty.meta ? (Refs){0} : members_of_type(x, ty.name);
}

static Ty value_of(Analyzer *x, Ref r) {
    const Decl *d = decl_of(r);
    Ty t = {0};
    switch (d->kind) {
        case DK_PACKAGE:
        case DK_INSTANCE: {
            StrView k = ada_key(x->arena, d);
            if (d->kind == DK_INSTANCE) {
                const StrView g = package_key(x, indexed_lower(x->arena, d->type), 0);
                if (g.len) k = g;
            }
            t.pkg = k;
            return t;
        }
        case DK_TYPE:
        case DK_SUBTYPE:
        case DK_TASK:
        case DK_PROTECTED:
            t.name = ada_key(x->arena, d);
            t.meta = true;
            return t;
        case DK_VALUE: t.name = d->enum_of; return t;
        case DK_EXCEPTION:
        case DK_PROCEDURE:
        case DK_ENTRY: return t;
        default: t.name = qualify_in(x, ada_nominal(x->arena, d->type), r); return t;
    }
}

int arg_count(Analyzer *x, int open) {
    const int close = match_close(x, open);
    if (close < 0) return -1;
    if (close == open + 1) return 0;
    int n = 1, depth = 0;
    for (int k = open + 1; k < close; k++) {
        if (sv_eq_cstr(raw(x, k), "(") || sv_eq_cstr(raw(x, k), "[")) depth++;
        if (sv_eq_cstr(raw(x, k), ")") || sv_eq_cstr(raw(x, k), "]")) depth--;
        if (depth == 0 && sv_eq_cstr(raw(x, k), ",")) n++;
    }
    return n;
}

StrView first_arg_type(Analyzer *x, int open, int depth) {
    const int close = match_close(x, open);
    if (close < 0 || close == open + 1) return SV_LIT("");
    int end = open + 1, d = 0;
    for (; end < close; end++) {
        if (sv_eq_cstr(raw(x, end), "(") || sv_eq_cstr(raw(x, end), "[")) d++;
        if (sv_eq_cstr(raw(x, end), ")") || sv_eq_cstr(raw(x, end), "]")) d--;
        if (d == 0 && (sv_eq_cstr(raw(x, end), ",") || sv_eq_cstr(raw(x, end), "=>"))) break;
    }
    if (end < close && sv_eq_cstr(raw(x, end), "=>")) return SV_LIT("");
    const Ty t = type_of(x, end - 1, depth + 1);
    if (!t.name.len || t.meta) return SV_LIT("");
    return ada_last_segment(t.name);
}

Ty type_of(Analyzer *x, int k, int depth) {
    Ty none = {0};
    if (k < 0 || depth > 40) return none;
    const StrView t = raw(x, k);
    if (sv_eq_cstr(t, ")")) {
        const int m = match_open(x, k);
        if (m < 0) return none;
        const int callee = m - 1;
        if (callee >= 1 && sv_eq_cstr(raw(x, callee - 1), "'")) { // T'Image (X), T'Value (S), T'Max (A, B)
            StrView a = word(x, callee);
            Ty v = {0};
            if (sv_eq_cstr(a, "image") || sv_eq_cstr(a, "wide_image") || sv_eq_cstr(a, "img")) {
                v.name = SV_LIT("string");
            } else if (sv_eq_cstr(a, "max") || sv_eq_cstr(a, "min") || sv_eq_cstr(a, "value") ||
                       sv_eq_cstr(a, "succ") || sv_eq_cstr(a, "pred") || sv_eq_cstr(a, "val")) {
                const Ty base = type_of(x, callee - 2, depth + 1);
                v.name = base.name;
            }
            return v;
        }
        if (callee >= 0 && sv_eq_cstr(raw(x, callee), "'")) { // a qualified expression T'(...)
            Ty v = type_of(x, callee - 1, depth + 1);
            v.meta = false;
            return v;
        }
        if (callee >= 0 && is_name(x, callee)) {
            const bool prefixed = callee >= 2 && sv_eq_cstr(raw(x, callee - 1), ".");
            Refs refs = decls_at(x, callee, depth + 1);
            if (refs.len) {
                const int nargs = arg_count(x, m);
                rank(&refs, prefixed && is_prefix_call(x, callee, depth + 1) ? nargs + 1 : nargs,
                     prefixed ? SV_LIT("") : first_arg_type(x, m, depth));
                Ref front = refs.items[0];
                if (ada_type_kind(decl_of(front)->kind)) { // a conversion: T (X)
                    Ty v = {0};
                    v.name = ada_key(x->arena, decl_of(front));
                    return v;
                }
                if (decl_of(front)->kind == DK_FUNCTION) return value_of(x, front);
                // An object called with an index: an array element.
                const Ty base = value_of(x, front);
                Ty v = {0};
                v.name = ada_nominal(x->arena, element_of(x, base.name));
                return v;
            }
            const Resolved res = prefixed ? (Resolved){0} : resolve_name(x, callee);
            if (res.local) {
                Ty v = {0};
                v.name = ada_nominal(x->arena, element_of(x, ada_nominal(x->arena, res.type)));
                return v;
            }
            return none;
        }
        if (callee >= 0 && (sv_eq_cstr(raw(x, callee), ")") || sv_eq_cstr(raw(x, callee), "]"))) {
            const Ty base = type_of(x, callee, depth + 1);
            Ty v = {0};
            v.name = ada_nominal(x->arena, element_of(x, base.name));
            return v;
        }
        return none;
    }
    if (!is_name(x, k) && !sv_eq_cstr(word(x, k), "all")) return none;
    if (k >= 1 && sv_eq_cstr(raw(x, k - 1), "'")) {
        StrView a = word(x, k);
        Ty v = {0};
        if (sv_eq_cstr(a, "image") || sv_eq_cstr(a, "img") || sv_eq_cstr(a, "wide_image")) v.name = SV_LIT("string");
        if (sv_eq_cstr(a, "first") || sv_eq_cstr(a, "last") || sv_eq_cstr(a, "succ") || sv_eq_cstr(a, "pred"))
            v = type_of(x, k - 2, depth + 1), v.meta = false;
        return v;
    }
    if (k >= 2 && sv_eq_cstr(raw(x, k - 1), ".")) {
        const Ty recv = type_of(x, k - 2, depth + 1);
        if (!ty_ok(recv)) return none;
        if (sv_eq_cstr(word(x, k), "all")) return recv;
        Refs ms = {0};
        {
            Refs list = members_of(x, recv);
            for (size_t i = 0; i < list.len; i++) {
                Ref m = list.items[i];
                if (sv_eq(decl_of(m)->lname, word(x, k))) arena_push(x->arena, &ms, m);
            }
        }
        if (!ms.len) return none;
        rank(&ms,
             sv_eq_cstr(raw(x, k + 1), "(") ? arg_count(x, k + 1) + (!recv.pkg.len ? 1 : 0) : (!recv.pkg.len ? 1 : 0),
             SV_LIT(""));
        return value_of(x, ms.items[0]);
    }
    const Resolved r = resolve_name(x, k);
    if (r.local) {
        Ty v = {0};
        v.name = ada_nominal(x->arena, r.type);
        return v;
    }
    if (!r.decls.len) return none;
    Refs refs = r.decls;
    rank(&refs, sv_eq_cstr(raw(x, k + 1), "(") ? arg_count(x, k + 1) : 0, SV_LIT(""));
    return value_of(x, refs.items[0]);
}

bool is_prefix_call(Analyzer *x, int k, int depth) {
    if (!(k >= 2 && sv_eq_cstr(raw(x, k - 1), "."))) return false;
    const Ty recv = type_of(x, k - 2, depth);
    return ty_ok(recv) && !recv.pkg.len && !recv.meta;
}

Refs decls_at(Analyzer *x, int k, int depth) {
    if (k >= 2 && sv_eq_cstr(raw(x, k - 1), ".")) {
        const Ty recv = type_of(x, k - 2, depth);
        Refs out = {0};
        if (!ty_ok(recv)) return out;
        {
            Refs list = members_of(x, recv);
            for (size_t i = 0; i < list.len; i++) {
                Ref m = list.items[i];
                if (sv_eq(decl_of(m)->lname, word(x, k))) arena_push(x->arena, &out, m);
            }
        }
        return out;
    }
    return resolve_name(x, k).decls;
}
int token_at(const IndexedDocument *doc, int line, int col, bool *inside) {
    *inside = false;
    int best = -1;
    if (line < 0 || (size_t)line >= doc->line_first_tok.len) return -1;
    for (size_t i = doc->line_first_tok.items[line]; i < doc->toks.len; i++) {
        Token t = doc->toks.items[i];
        if (t.line > line || t.kind == TK_NEWLINE) break;
        int end = t.col + (int)t.text.len;
        if (col >= t.col && col < end) {
            *inside = true;
            return (int)i;
        }
        if (col == end && t.kind == TK_IDENT) best = (int)i;
    }
    return best;
}
int name_at(const IndexedDocument *doc, int line, int col) {
    bool inside;
    int i = token_at(doc, line, col, &inside);
    return i < 0 || doc->toks.items[i].kind != TK_IDENT ? -1 : doc->tok2sig.items[i];
}
int decl_at_site(const IndexedDocument *doc, int k) {
    Token t = token_at_sig(doc, k);
    DeclIds *ids = strmap_get(&doc->decls->by_name, doc->lw.items[k]);
    if (ids)
        for (size_t j = 0; j < ids->len; j++) {
            int i = ids->items[j];
            const Decl *d = &doc->decls->decls.items[i];
            if (d->line == t.line && d->col == t.col) return i;
        }
    return -1;
}
Refs counterparts(Analyzer *x, const FileDecls *file, const Decl *d) {
    Refs out = {0};
    if (!(ada_subprogram_kind(d->kind) || d->kind == DK_PACKAGE || d->kind == DK_TASK || d->kind == DK_PROTECTED))
        return out;
    Refs candidates = named(x, d->lname);
    for (size_t i = 0; i < candidates.len; i++) {
        Ref r = candidates.items[i];
        const Decl *o = decl_of(r);
        if ((r.file == file && o == d) || o->kind != d->kind || o->body == d->body ||
            !sv_eq(o->container, d->container))
            continue;
        arena_push(x->arena, &out, r);
    }
    if (ada_subprogram_kind(d->kind) && out.len > 1) {
        StrView key = profile_key(x, d, 0);
        Refs same = {0}, arity = {0};
        for (size_t i = 0; i < out.len; i++) {
            Ref r = out.items[i];
            const Decl *o = decl_of(r);
            if (sv_eq(profile_key(x, o, 0), key)) arena_push(x->arena, &same, r);
            if (o->params.len == d->params.len) arena_push(x->arena, &arity, r);
        }
        if (same.len) return same;
        if (arity.len) return arity;
    }
    return out;
}
Resolved resolve_at(Analyzer *x, int k) {
    int site = decl_at_site(x->doc, k);
    if (site < 0) {
        if (k >= 2 && sv_eq_cstr(raw(x, k - 1), ".")) return (Resolved){.decls = decls_at(x, k, 0)};
        return resolve_name(x, k);
    }
    Ref self = {x->doc->decls, site};
    Resolved result = {0};
    if (decl_of(self)->body) result.decls = counterparts(x, self.file, decl_of(self));
    arena_push(x->arena, &result.decls, self);
    return result;
}
