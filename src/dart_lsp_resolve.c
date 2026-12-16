#include "dart_lsp_resolve.h"
static void add_file(Analyzer *x, StrMap *seen, const FileDecls *f) {
    if (!f) return;
    bool added;
    strmap_put(seen, f->real.len ? f->real : f->path, &added);
    if (added) arena_push(x->arena, &x->files, f);
}
static void add_map(Analyzer *x, StrMap *seen, const StrMap *map) {
    size_t *order = strmap_sorted_order(map);
    for (size_t i = 0; i < strmap_len(map); i++)
        add_file(x, seen, *(FileDecls **)strmap_value_at(map, order[i]));
    free(order);
}
Analyzer dart_analyzer(Arena *a, IndexedWorkspace *w, const Doc *doc) {
    Analyzer x = {.arena = a, .doc = doc};
    StrMap seen;
    strmap_init(&seen, 1);
    if (doc) {
        add_file(&x, &seen, doc->decls);
        for (size_t i = 0; i < doc->libs.len; i++)
            add_file(&x, &seen, doc->libs.items[i]);
    }
    add_map(&x, &seen, &w->files);
    if (!doc) add_map(&x, &seen, &w->cache);
    strmap_free(&seen);
    return x;
}
static void add_refs(Analyzer *x, Refs *out, const FileDecls *f, const Indices *ids) {
    if (ids)
        for (size_t j = 0; j < ids->len; j++)
            arena_push(x->arena, out, ((Ref){f, ids->items[j]}));
}
Refs named(Analyzer *x, StrView name) {
    Refs refs = {0};
    for (size_t i = 0; i < x->files.len; i++) {
        const FileDecls *f = x->files.items[i];
        add_refs(x, &refs, f, strmap_get(&f->by_name, name));
    }
    return refs;
}
Refs prefix_named(Analyzer *x, StrView prefix, StrView name) {
    Refs out = {0};
    Files files = prefix_files(x, prefix);
    for (size_t i = 0; i < files.len; i++) {
        const FileDecls *f = files.items[i];
        Indices *ids = strmap_get(&f->by_name, name);
        if (ids)
            for (size_t j = 0; j < ids->len; j++) {
                Ref r = {f, ids->items[j]};
                if (!decl_of(r)->container.len) arena_push(x->arena, &out, r);
            }
    }
    return out;
}
int prev_sig(const Doc *doc, int i) {
    for (int k = i - 1; k >= 0; k--) {
        if (!is_comment(tok_at(doc, k))) return k;
    }
    return -1;
}

int next_sig(const Doc *doc, int i) {
    for (int k = i + 1; k < nt(doc); k++) {
        if (!is_comment(tok_at(doc, k))) return k;
    }
    return nt(doc);
}

// The token covering (line, col); `*inside` when the position is strictly inside it (or at its end
// for an identifier, so a cursor just after a name still finds it).
int token_at(const Doc *doc, int line, int col, bool *inside) {
    if (inside) *inside = false;
    int lo = 0, hi = nt(doc);
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        Token t = tok_at(doc, mid);
        if (t.end_line < line || (t.end_line == line && t.end_col <= col)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    // lo: the first token ending after the position.
    const int from = max_int(0, lo - 1), to = min_int(nt(doc), lo + 2);
    for (int k = from; k < to; k++) {
        Token t = tok_at(doc, k);
        const bool after_start = t.line < line || (t.line == line && t.col <= col);
        const bool before_end = t.end_line > line || (t.end_line == line && t.end_col > col);
        if (after_start && before_end) {
            if (inside) *inside = true;
            return k;
        }
    }
    // Just after an identifier (the cursor at the end of a name), unless another token starts there.
    for (int k = from; k < to; k++) {
        Token t = tok_at(doc, k);
        if (t.kind == TK_IDENT && t.end_line == line && t.end_col == col) return k;
    }
    return -1;
}

// The first token at or after (line, col).
int token_index_at(const Doc *doc, int line, int col) {
    int lo = 0, hi = nt(doc);
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        Token t = tok_at(doc, mid);
        if (t.line < line || (t.line == line && t.col < col)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

const Decl *enclosing_type_decl(const Doc *doc, int i) {
    const Decl *best = NULL;
    if (!nt(doc)) return NULL;
    Token t = tok_at(doc, min_int(i, nt(doc) - 1));
    for (size_t j = 0; j < doc->decls->decls.len; j++) {
        const Decl *d = &doc->decls->decls.items[j];
        if (!is_type_kind(d->kind) || d->kind == DK_TYPEDEF || d->body_end_line < 0) continue;
        bool after = d->line < t.line || (d->line == t.line && d->col <= t.col);
        if (after && d->body_end_line >= t.line && (!best || d->line >= best->line)) best = d;
    }
    return best;
}
StrView enclosing_type(const Doc *doc, int i) {
    const Decl *d = enclosing_type_decl(doc, i);
    return !d ? SV_LIT("") : d->kind == DK_EXTENSION ? d->ext_on : d->name;
}
const Local *local_at(const Doc *doc, int at, StrView name) {
    const Local *best = NULL;
    for (size_t i = 0; i < doc->locals.len; i++) {
        const Local *l = &doc->locals.items[i];
        if (!sv_eq(l->name, name) || at < l->scope_s || at > l->scope_e || (!l->param && at < l->decl_tok)) continue;
        if (!best || best->scope_s <= l->scope_s) best = l;
    }
    return best;
}
Refs members_of(Analyzer *x, StrView type) {
    Refs out = {0};
    IndexedStrings work = {0};
    StrMap visited;
    strmap_init(&visited, 1);
    StrView base = base_name(type);
    if (base.len && !sv_eq_cstr(base, "Object")) arena_push(x->arena, &work, SV_LIT("Object"));
    arena_push(x->arena, &work, base);
    while (work.len && strmap_len(&visited) < 40) {
        StrView t = work.items[--work.len];
        if (!t.len) continue;
        bool added;
        strmap_put(&visited, t, &added);
        if (!added) continue;
        for (size_t i = 0; i < x->files.len; i++) {
            const FileDecls *f = x->files.items[i];
            add_refs(x, &out, f, strmap_get(&f->by_container, t));
            Indices *ids = strmap_get(&f->by_name, t);
            if (ids)
                for (size_t j = 0; j < ids->len; j++) {
                    const Decl *d = &f->decls.items[ids->items[j]];
                    if (d->kind == DK_TYPEDEF && d->type.len) arena_push(x->arena, &work, base_name(d->type));
                    if (is_type_kind(d->kind))
                        for (size_t k = 0; k < d->supers.len; k++)
                            arena_push(x->arena, &work, d->supers.items[k]);
                }
        }
        for (size_t i = 0; i < x->files.len; i++) {
            const FileDecls *f = x->files.items[i];
            for (size_t j = 0; j < f->decls.len; j++) {
                const Decl *d = &f->decls.items[j];
                if (d->kind == DK_EXTENSION && sv_eq(d->ext_on, t))
                    add_refs(x, &out, f, strmap_get(&f->by_container, d->name));
            }
        }
    }
    strmap_free(&visited);
    return out;
}
Refs member_named(Analyzer *x, StrView type, StrView name) {
    Refs ms = members_of(x, type);
    size_t n = 0;
    for (size_t i = 0; i < ms.len; i++)
        if (sv_eq(decl_of(ms.items[i])->name, name)) ms.items[n++] = ms.items[i];
    ms.len = n;
    return ms;
}
Resolved resolve(Analyzer *x, int ti) {
    const Doc *doc = x->doc;
    Resolved out = {0};
    Token t = tok_at(doc, ti);
    if (t.kind != TK_IDENT) return out;
    StrView name = t.text;
    int p = prev_sig(doc, ti);
    Token prev = tok_at(doc, p);
    if (is_p(prev, ".") || is_p(prev, "?.") || is_p(prev, "..") || is_p(prev, "?..")) {
        Ty recv = receiver_type(x, p);
        if (recv.prefix.len) {
            out.decls = prefix_named(x, recv.prefix, name);
            return out;
        }
        if (ty_ok(recv)) {
            Refs ms = member_named(x, recv.name, name);
            for (size_t i = 0; i < ms.len; i++) {
                const Decl *d = decl_of(ms.items[i]);
                if (recv.meta ? !(d->is_static || d->kind == DK_CONSTRUCTOR || d->kind == DK_ENUMVALUE)
                              : d->kind == DK_CONSTRUCTOR)
                    continue;
                arena_push(x->arena, &out.decls, ms.items[i]);
            }
            if (out.decls.len) return out;
        }
        Refs candidates = named(x, name);
        for (size_t i = 0; i < candidates.len && out.decls.len < 12; i++) {
            const Decl *d = decl_of(candidates.items[i]);
            if (d->container.len && !is_type_kind(d->kind)) arena_push(x->arena, &out.decls, candidates.items[i]);
        }
        return out;
    }
    out.local = local_at(doc, ti, name);
    if (out.local) {
        out.type = local_type(x, out.local);
        return out;
    }
    StrView self = enclosing_type(doc, ti);
    if (self.len) {
        out.decls = member_named(x, self, name);
        if (out.decls.len) return out;
    }
    Refs all = named(x, name);
    bool types = false;
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < all.len; i++) {
            const Decl *d = decl_of(all.items[i]);
            if (is_type_kind(d->kind) == pass || (pass && d->container.len)) continue;
            if (!pass) types = true;
            arena_push(x->arena, &out.decls, all.items[i]);
        }
    if (types && is_p(tok_at(doc, next_sig(doc, ti)), "(")) {
        Refs ms = members_of(x, name);
        for (size_t i = 0; i < ms.len; i++) {
            const Decl *d = decl_of(ms.items[i]);
            if (d->kind == DK_CONSTRUCTOR && sv_eq(d->name, name) && sv_eq(d->container, name))
                arena_push(x->arena, &out.decls, ms.items[i]);
        }
    }
    return out;
}
