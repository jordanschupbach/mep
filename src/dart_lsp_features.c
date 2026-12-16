#include "dart_lsp_resolve.h"
#include "base/sort.h"
enum {
    COMP_TEXT = 1,
    COMP_METHOD = 2,
    COMP_FUNCTION = 3,
    COMP_CONSTRUCTOR = 4,
    COMP_FIELD = 5,
    COMP_VARIABLE = 6,
    COMP_CLASS = 7,
    COMP_INTERFACE = 8,
    COMP_MODULE = 9,
    COMP_PROPERTY = 10,
    COMP_VALUE = 12,
    COMP_ENUM = 13,
    COMP_KEYWORD = 14,
    COMP_SNIPPET = 15,
    COMP_ENUMMEMBER = 20,
    COMP_CONSTANT = 21,
    COMP_STRUCT = 22,
    COMP_OPERATOR = 24,
    COMP_TYPEPARAMETER = 25,
};
enum {
    SYM_FILE = 1,
    SYM_MODULE = 2,
    SYM_NAMESPACE = 3,
    SYM_CLASS = 5,
    SYM_METHOD = 6,
    SYM_PROPERTY = 7,
    SYM_FIELD = 8,
    SYM_CONSTRUCTOR = 9,
    SYM_ENUM = 10,
    SYM_INTERFACE = 11,
    SYM_FUNCTION = 12,
    SYM_VARIABLE = 13,
    SYM_CONSTANT = 14,
    SYM_ENUMMEMBER = 22,
    SYM_STRUCT = 23,
    SYM_OPERATOR = 25,
    SYM_TYPEPARAMETER = 26,
};
static int completion_kind(const Decl *d) {
    switch (d->kind) {
        case DK_CLASS: return COMP_CLASS;
        case DK_MIXIN: return COMP_INTERFACE;
        case DK_ENUM: return COMP_ENUM;
        case DK_EXTENSION: return COMP_MODULE;
        case DK_EXTTYPE: return COMP_STRUCT;
        case DK_TYPEDEF: return COMP_TYPEPARAMETER;
        case DK_FUNCTION: return COMP_FUNCTION;
        case DK_METHOD: return COMP_METHOD;
        case DK_GETTER:
        case DK_SETTER: return COMP_PROPERTY;
        case DK_OPERATOR: return COMP_OPERATOR;
        case DK_CONSTRUCTOR: return COMP_CONSTRUCTOR;
        case DK_FIELD: return COMP_FIELD;
        case DK_VARIABLE: return COMP_VARIABLE;
        case DK_ENUMVALUE: return COMP_ENUMMEMBER;
    }
    return COMP_TEXT;
}

static int symbol_kind(const Decl *d) {
    switch (d->kind) {
        case DK_CLASS: return SYM_CLASS;
        case DK_MIXIN: return SYM_INTERFACE;
        case DK_ENUM: return SYM_ENUM;
        case DK_EXTENSION: return SYM_NAMESPACE;
        case DK_EXTTYPE: return SYM_STRUCT;
        case DK_TYPEDEF: return SYM_TYPEPARAMETER;
        case DK_FUNCTION: return SYM_FUNCTION;
        case DK_METHOD: return SYM_METHOD;
        case DK_GETTER:
        case DK_SETTER: return SYM_PROPERTY;
        case DK_OPERATOR: return SYM_OPERATOR;
        case DK_CONSTRUCTOR: return SYM_CONSTRUCTOR;
        case DK_FIELD: return SYM_FIELD;
        case DK_VARIABLE: return SYM_VARIABLE;
        case DK_ENUMVALUE: return SYM_ENUMMEMBER;
    }
    return SYM_VARIABLE;
}

typedef struct {
    Arena *a;
    StrView prefix;
    int start, end;
    IndexedCompletions out;
    StrMap seen;
} CompletionList;
static void offer(CompletionList *l, StrView name, int kind, StrView detail, StrView doc) {
    if (l->out.len >= 400 || !sv_eq_ignore_ascii_case(sv_sub(name, 0, l->prefix.len), l->prefix)) return;
    bool added;
    strmap_put(&l->seen, name, &added);
    if (!added) return;
    IndexedCompletion c = {name, name, kind, detail, doc.len ? render_doc(l->a, doc) : SV_LIT(""), l->start, l->end};
    arena_push(l->a, &l->out, c);
}
static void offer_decl(CompletionList *l, const Decl *d) {
    if (d->kind != DK_OPERATOR && d->name.len && !sv_starts_with(d->name, SV_LIT("on ")))
        offer(l, d->name, completion_kind(d), d->signature, d->doc);
}
static void offer_members(CompletionList *l, Analyzer *x, int dot) {
    Ty recv = receiver_type(x, dot);
    if (recv.prefix.len) {
        Files files = prefix_files(x, recv.prefix);
        for (size_t i = 0; i < files.len; i++) {
            Decls ds = files.items[i]->decls;
            for (size_t j = 0; j < ds.len; j++) {
                const Decl *d = &ds.items[j];
                if (!d->container.len && !sv_starts_with(d->name, SV_LIT("_"))) offer_decl(l, d);
            }
        }
        return;
    }
    if (!ty_ok(recv)) return;
    Refs refs = members_of(x, recv.name);
    for (size_t i = 0; i < refs.len; i++) {
        const Decl *d = decl_of(refs.items[i]);
        if (recv.meta != (d->is_static || d->kind == DK_CONSTRUCTOR || d->kind == DK_ENUMVALUE)) continue;
        if (d->kind == DK_CONSTRUCTOR && sv_eq(d->name, d->container)) continue;
        offer_decl(l, d);
    }
    if (!recv.meta) {
        offer(l, SV_LIT("toString"), COMP_METHOD, SV_LIT(""), SV_LIT(""));
        offer(l, SV_LIT("hashCode"), COMP_PROPERTY, SV_LIT(""), SV_LIT(""));
        offer(l, SV_LIT("runtimeType"), COMP_PROPERTY, SV_LIT(""), SV_LIT(""));
        offer(l, SV_LIT("noSuchMethod"), COMP_METHOD, SV_LIT(""), SV_LIT(""));
    }
}
static void offer_visible(CompletionList *l, Analyzer *x, int cur) {
    const Doc *doc = x->doc;
    for (size_t i = 0; i < doc->locals.len; i++) {
        const Local *lc = &doc->locals.items[i];
        if (cur < lc->scope_s || cur > lc->scope_e || (!lc->param && cur <= lc->decl_tok)) continue;
        offer(l, lc->name, COMP_VARIABLE, local_type(x, lc), SV_LIT(""));
    }
    StrView self = enclosing_type(doc, min_int(cur, max_int(0, nt(doc) - 1)));
    if (self.len) {
        Refs refs = members_of(x, self);
        for (size_t i = 0; i < refs.len; i++) {
            const Decl *d = decl_of(refs.items[i]);
            if (d->kind != DK_CONSTRUCTOR) offer_decl(l, d);
        }
    }
    for (size_t i = 0; i < doc->decls->imports.len; i++) {
        Import im = doc->decls->imports.items[i];
        if (im.prefix.len)
            offer(l, im.prefix, COMP_MODULE,
                  indexed_concat(l->a, SV_LIT("import '"), im.uri, SV_LIT("' as "), im.prefix), SV_LIT(""));
    }
    for (size_t i = 0; i < x->files.len && l->out.len < 400; i++) {
        const FileDecls *f = x->files.items[i];
        if (i && !l->prefix.len) {
            bool imported = false;
            for (size_t j = 0; j < doc->libs.len; j++)
                if (doc->libs.items[j] == f) imported = true;
            if (!imported) continue;
        }
        for (size_t j = 0; j < f->decls.len; j++) {
            const Decl *d = &f->decls.items[j];
            if (d->container.len || d->kind == DK_EXTENSION || (i && sv_starts_with(d->name, SV_LIT("_")))) continue;
            offer_decl(l, d);
        }
    }
    for (size_t i = 0; dart_keywords[i]; i++)
        offer(l, sv_from_cstr(dart_keywords[i]), COMP_KEYWORD, SV_LIT(""), SV_LIT(""));
    for (size_t i = 0; dart_core_names[i]; i++) {
        StrView k = sv_from_cstr(dart_core_names[i]);
        bool fn = islower((unsigned char)k.ptr[0]) && !sv_eq_cstr(k, "int") && !sv_eq_cstr(k, "double") &&
                  !sv_eq_cstr(k, "num") && !sv_eq_cstr(k, "bool");
        offer(l, k, fn ? COMP_FUNCTION : COMP_CLASS, SV_LIT(""), SV_LIT(""));
    }
}
IndexedCompletions indexed_completions(IndexedQuery q) {
    const Doc *doc = q.doc;
    if (q.line < 0 || (size_t)q.line >= doc->lines.len) return (IndexedCompletions){0};
    StrView line = doc->lines.items[q.line];
    int col = max_int(0, min_int(q.col, (int)line.len)), ws = col;
    while (ws && is_ident_char((unsigned char)line.ptr[ws - 1]))
        ws--;
    bool inside = false;
    int at = token_at(doc, q.line, max_int(0, col - 1), &inside);
    if (at >= 0 && inside) {
        Token t = tok_at(doc, at);
        bool closed = t.kind == TK_STRING && t.end_line == q.line && t.end_col == col && t.text.len >= 2 &&
                      (t.text.ptr[t.text.len - 1] == '\'' || t.text.ptr[t.text.len - 1] == '"');
        if ((t.kind == TK_STRING || is_comment(t)) && !closed) return (IndexedCompletions){0};
    }
    int dot = -1, k = ws - 1;
    while (k >= 0 && (line.ptr[k] == ' ' || line.ptr[k] == '\t'))
        k--;
    if (k >= 0 && line.ptr[k] == '.') {
        dot = token_at(doc, q.line, k, &inside);
        Token t = tok_at(doc, dot);
        if (!(is_p(t, ".") || is_p(t, "?.") || is_p(t, "..") || is_p(t, "?.."))) dot = -1;
    }
    Analyzer x = dart_analyzer(q.arena, doc->workspace, doc);
    CompletionList list = {.a = q.arena, .prefix = sv_sub(line, (size_t)ws, (size_t)(col - ws)), .start = ws, .end = col};
    strmap_init(&list.seen, 1);
    if (dot >= 0)
        offer_members(&list, &x, dot);
    else
        offer_visible(&list, &x, token_index_at(doc, q.line, col));
    strmap_free(&list.seen);
    return list.out;
}
IndexedSymbols indexed_symbols(IndexedQuery q) {
    IndexedSymbols out = {0};
    StrMap types;
    strmap_init(&types, sizeof(int));
    const Doc *doc = q.doc;
    for (size_t i = 0; i < doc->decls->decls.len; i++) {
        const Decl *d = &doc->decls->decls.items[i];
        StrView name = d->kind == DK_CONSTRUCTOR ? qualified(q.arena, d) : d->name;
        if (d->kind == DK_EXTENSION && sv_starts_with(name, SV_LIT("on ")))
            name = indexed_concat(q.arena, SV_LIT("extension "), name);
        int end = d->body_end_line >= 0 ? d->body_end_line : d->line;
        int width = (int)doc->lines.items[min_int(end, (int)doc->lines.len - 1)].len;
        const int *p = strmap_get(&types, d->container);
        IndexedSymbol s = {
            name,       d->signature, symbol_kind(d), {d->line, 0, end, width}, {d->line, d->col, d->line, d->end_col},
            p ? *p : -1};
        if (is_type_kind(d->kind)) *(int *)strmap_put(&types, d->name, NULL) = (int)out.len;
        arena_push(q.arena, &out, s);
    }
    strmap_free(&types);
    return out;
}
