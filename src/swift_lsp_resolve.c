#include "swift_lsp_resolve.h"
#include "base/sort.h"
int prev_sig(const IndexedDocument *doc, int i) {
    i--;
    while (i >= 0 && !sig_tok(doc->toks.items[(size_t)(i)]))
        i--;
    return i;
}

int next_sig_tok(const IndexedDocument *doc, int i) {
    i++;
    while (i < (int)(doc->toks.len) && !sig_tok(doc->toks.items[(size_t)(i)]))
        i++;
    return i;
}

// The token containing (line, col), or the one ending at col; -1 when none. *inside: col is within it.
int token_at(const IndexedDocument *doc, int line, int col, bool *inside) {
    if (inside) *inside = false;
    if (line < 0 || (size_t)(line) >= doc->line_first_tok.len) return -1;
    size_t i = doc->line_first_tok.items[(size_t)(line)];
    // A multi-line token starting on an earlier line.
    if (i > 0 && doc->toks.items[i - 1].end_line >= line && doc->toks.items[i - 1].line < line) {
        if (inside) *inside = true;
        return (int)(i - 1);
    }
    int best = -1;
    for (; i < doc->toks.len && doc->toks.items[i].line == line; i++) {
        Token t = doc->toks.items[i];
        if (t.kind == SWIFT_TOK_NEWLINE) break;
        const int end = t.col + (int)(t.text.len);
        if (col >= t.col && col < end) {
            if (inside) *inside = true;
            return (int)(i);
        }
        if (col == end) best = (int)(i);
    }
    return best;
}

int match_open(const IndexedDocument *doc, int close) {
    int depth = 0;
    for (int i = close; i >= 0; i--) {
        Token t = doc->toks.items[(size_t)(i)];
        if (is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) depth++;
        if (is_p(t, "(") || is_p(t, "[") || is_p(t, "{")) {
            if (--depth == 0) return i;
        }
    }
    return -1;
}

int match_close(const IndexedDocument *doc, int open) {
    int depth = 0;
    for (size_t i = (size_t)(open); i < doc->toks.len; i++) {
        Token t = doc->toks.items[i];
        if (is_p(t, "(") || is_p(t, "[") || is_p(t, "{")) depth++;
        if (is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) {
            if (--depth == 0) return (int)(i);
        }
    }
    return (int)(doc->toks.len);
}

int arg_count(const IndexedDocument *doc, int open) {
    const int close = match_close(doc, open);
    int n = 0, depth = 0;
    bool any = false;
    for (int i = open + 1; i < close; i++) {
        Token t = doc->toks.items[(size_t)(i)];
        if (!sig_tok(t)) continue;
        any = true;
        if (is_p(t, "(") || is_p(t, "[") || is_p(t, "{")) depth++;
        if (is_p(t, ")") || is_p(t, "]") || is_p(t, "}")) depth--;
        if (depth == 0 && is_p(t, ",")) n++;
    }
    return any ? n + 1 : 0;
}

StrView enclosing_type(const IndexedDocument *doc, size_t at) {
    const Frame *best = NULL;
    for (size_t i = 0; i < doc->frames.len; i++) {
        const Frame *f = &doc->frames.items[i];
        if (f->kind == 1 && f->open < at && at <= f->close && (!best || f->open > best->open)) best = f;
    }
    return best ? best->container : SV_LIT("");
}
const Local *local_at(const IndexedDocument *doc, size_t at, StrView name) {
    const Local *best = NULL;
    for (size_t i = 0; i < doc->locals.len; i++) {
        const Local *l = &doc->locals.items[i];
        if (!sv_eq(l->name, name) || at < l->scope_s || at > l->scope_e || (!l->param && at < l->decl_tok)) continue;
        if (!best || l->scope_s >= best->scope_s) best = l;
    }
    return best;
}
static int score(const Decl *d, int args) {
    if (!d->has_params) return 2;
    int required = 0;
    for (size_t i = 0; i < d->params.len; i++)
        if (!d->params.items[i].has_default) required++;
    if (args >= required && args <= (int)d->params.len) return args == (int)d->params.len ? 0 : 1;
    return 3;
}
static int compare_calls(const void *l, const void *r, void *ctx) {
    int args = *(int *)ctx;
    return score(decl_of(*(const Ref *)l), args) - score(decl_of(*(const Ref *)r), args);
}
void rank_overloads(Refs *refs, int nargs) {
    if (nargs >= 0) sort_stable(refs->items, refs->len, sizeof(Ref), compare_calls, &nargs);
}
Resolved resolve(Analyzer *x, int ti) {
    Resolved res = {0};
    const IndexedDocument *doc = x->doc;
    if (ti < 0 || (size_t)ti >= doc->toks.len) return res;
    Token t = doc->toks.items[ti];
    if (!is_name(t) && !is_kw(t, "init") && !is_kw(t, "self") && !is_kw(t, "Self")) return res;
    StrView name = unticked(t.text);
    int prev = prev_sig(doc, ti), next = next_sig_tok(doc, ti);
    bool call = next < (int)doc->toks.len && is_p(doc->toks.items[next], "(") && doc->toks.items[next].line == t.line;
    int nargs = call ? arg_count(doc, next) : -1;
    DeclIds *ids = strmap_get(&doc->decls->by_name, name);
    if (ids)
        for (size_t i = 0; i < ids->len; i++) {
            Ref r = {doc->decls, ids->items[i]};
            const Decl *d = decl_of(r);
            if (d->line == t.line && d->col == t.col) {
                arena_push(x->arena, &res.decls, r);
                return res;
            }
        }
    if (prev >= 0 && is_p(doc->toks.items[prev], ".")) {
        Ty recv = receiver_type(x, prev);
        if (!recv.name.len) {
            Refs all = named(x, name);
            for (size_t i = 0; i < all.len && res.decls.len < 12; i++)
                if (decl_of(all.items[i])->container.len) arena_push(x->arena, &res.decls, all.items[i]);
        } else {
            Refs ms = members_named(x, recv.name, name);
            if (call && !(recv.meta && sv_eq_cstr(name, "init")))
                for (size_t i = 0; i < ms.len; i++) {
                    DeclKind kind = decl_of(ms.items[i])->kind;
                    if (is_func_kind(kind) || kind == DK_CASE || is_type_kind(kind))
                        arena_push(x->arena, &res.decls, ms.items[i]);
                }
            if (!res.decls.len) res.decls = ms;
        }
        rank_overloads(&res.decls, nargs);
        return res;
    }
    res.local = local_at(doc, (size_t)ti, name);
    if (res.local) {
        res.type = local_type(x, res.local, 0).name;
        return res;
    }
    StrView self = enclosing_type(doc, (size_t)ti);
    if (self.len) {
        res.decls = members_named(x, self, name);
        if (res.decls.len) {
            rank_overloads(&res.decls, nargs);
            return res;
        }
    }
    Refs types = type_decls(x, name);
    if (types.len) {
        if (call) {
            res.decls = members_named(x, name, SV_LIT("init"));
            rank_overloads(&res.decls, nargs);
        }
        for (size_t i = 0; i < types.len; i++)
            arena_push(x->arena, &res.decls, types.items[i]);
        return res;
    }
    Refs hits = named(x, name);
    for (size_t i = 0; i < hits.len; i++) {
        const Decl *d = decl_of(hits.items[i]);
        if ((d->container.len && d->depth >= 0) || d->kind == DK_IMPORT) continue;
        arena_push(x->arena, &res.decls, hits.items[i]);
    }
    rank_overloads(&res.decls, nargs);
    return res;
}
