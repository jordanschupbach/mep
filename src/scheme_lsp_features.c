#include "scheme_lsp_internal.h"
#include "base/map.h"
#include "base/sort.h"
#include <ctype.h>
#include <string.h>

static bool symbol_char(char c) {
    return !isspace((unsigned char)c) && (!c || !strchr("()[]\";'`,", c));
}
static int symbol_node(IndexedQuery q) {
    int best = -1;
    for (size_t i = 0; i < q.doc->read.nodes.len; i++) {
        const SchemeNode *n = &q.doc->read.nodes.items[i];
        if (n->kind != SCM_SYMBOL || !scheme_range_contains(n->range, q.line, q.col)) continue;
        best = (int)i;
        if (pos_less(q.line, q.col, n->range.end_line, n->range.end_col)) break;
    }
    return best;
}
static const Binding *binding_for(const IndexedDocument *d, int node) {
    if (node < 0) return NULL;
    int occurrence = d->occ_of_node[node];
    if (occurrence < 0) return NULL;
    int b = d->occs.items[occurrence].binding;
    return b < 0 ? NULL : &d->bindings.items[b];
}
typedef ARRAY(const SchemeVocabEntry *) Entries;
static Entries vocabulary(Arena *a, const IndexedDocument *d, StrView name) {
    Entries entries = {0};
    SchemeVocabSpan span = scheme_vocab(name);
    // Imported modules take precedence, in import order, then (guile).
    if (d)
        for (size_t i = 0; i < d->modules.len; i++)
            for (const SchemeVocabEntry *e = span.begin; e != span.end; e++)
                if (sv_eq_cstr(d->modules.items[i], e->module)) arena_push(a, &entries, e);
    if (!d || d->guile_visible)
        for (const SchemeVocabEntry *e = span.begin; e != span.end; e++)
            if (!d || !strcmp(e->module, "guile")) arena_push(a, &entries, e);
    return entries;
}

StrView scheme_binding_title(Arena *a, const Binding *b) {
    switch (b->kind) {
        case BK_GLOBAL:
            return sv_eq_cstr(b->origin, "generic") || sv_eq_cstr(b->origin, "slot accessor") ? b->origin
                                                                                              : SV_LIT("variable");
        case BK_FUNCTION: return b->origin.len ? b->origin : SV_LIT("procedure");
        case BK_MACRO: return SV_LIT("macro");
        case BK_RECORD: return b->origin.len ? b->origin : SV_LIT("record type");
        case BK_LEXICAL:
        case BK_DESTRUCTURED: return indexed_concat(a, SV_LIT("local variable ("), b->origin, SV_LIT(")"));
        case BK_PARAM:
        case BK_PATTERN: return b->origin;
        case BK_INTERNAL: return b->sig.len ? SV_LIT("internal procedure") : SV_LIT("internal definition");
        case BK_LOOP_NAME: return SV_LIT("named let loop");
    }
    return SV_LIT("");
}
static StrView vocab_text(Arena *a, Entries entries, bool markdown) {
    if (!entries.len) return SV_LIT("");
    const SchemeVocabEntry *first = entries.items[0];
    const char *sig = NULL;
    const char *kind = first->kind == SCHEME_VOCAB_SYNTAX      ? "syntax"
                       : first->kind == SCHEME_VOCAB_PROCEDURE ? "procedure"
                                                               : "variable";
    IndexedStrings seen = {0};
    for (size_t i = 0; i < entries.len; i++) {
        const SchemeVocabEntry *e = entries.items[i];
        if (!sig && *e->signature) sig = e->signature;
        StrView module = sv_from_cstr(e->module);
        if (seen.len < 6 && !scheme_has(seen, module)) arena_push(a, &seen, module);
    }
    Str out = {0};
    if (markdown) str_append_cstr(&out, "```scheme\n");
    str_append_cstr(&out, sig ? sig : first->name);
    if (markdown) str_append_cstr(&out, "\n```");
    str_appendf(&out, "\n\n*%s*", kind);
    for (size_t i = 0; i < seen.len; i++)
        str_appendf(&out, "%s(%s)", i ? ", " : " — ", seen.items[i].ptr);
    if (!markdown) str_push(&out, '\n');
    return indexed_take(a, &out);
}
StrView scheme_vocab_doc(Arena *a, StrView name) {
    return vocab_text(a, vocabulary(a, NULL, name), false);
}

typedef struct {
    IndexedCompletions items;
    StrMap seen;
    StrView prefix;
    int start, end;
} CompletionList;
static bool suggest(CompletionList *list, StrView name) {
    if (!sv_starts_with(name, list->prefix)) return false;
    bool added = false;
    strmap_put(&list->seen, name, &added);
    return added;
}
static void add_item(Arena *a, CompletionList *list, StrView name, int kind, StrView detail) {
    IndexedCompletion item = {.label = name,
                              .insert_text = name,
                              .kind = kind,
                              .detail = detail,
                              .replace_start = list->start,
                              .replace_end = list->end};
    arena_push(a, &list->items, item);
}
IndexedCompletions indexed_completions(IndexedQuery q) {
    const IndexedDocument *d = q.doc;
    CompletionList list = {0};
    if (q.line < 0 || (size_t)q.line >= d->lines.len) return list.items;
    StrView line = d->lines.items[q.line];
    int col = q.col < 0 ? 0 : (size_t)q.col > line.len ? (int)line.len : q.col;
    int start = col;
    while (start > 0 && symbol_char(line.ptr[start - 1]))
        start--;
    if (start < col && line.ptr[start] == '#') return list.items;
    list.prefix = sv_sub(line, (size_t)start, (size_t)(col - start));
    list.start = start;
    list.end = col;
    strmap_init(&list.seen, 1);
    for (size_t i = 0; i < d->scopes.len; i++) {
        const Scope *s = &d->scopes.items[i];
        if (i && (!scheme_range_contains(s->range, q.line, col) || !pos_less(s->range.line, s->range.col, q.line, col)))
            continue;
        for (size_t j = 0; j < s->bindings.len; j++) {
            const Binding *b = &d->bindings.items[s->bindings.items[j]];
            if (b->range.line == q.line && b->range.col == start) continue;
            if (!suggest(&list, b->name)) continue;
            int kind = b->kind == BK_FUNCTION || b->kind == BK_LOOP_NAME || b->sig.len ? 3
                       : b->kind == BK_MACRO                                           ? 14
                       : b->kind == BK_RECORD                                          ? 22
                                                                                       : 6;
            add_item(q.arena, &list, b->name, kind, b->sig.len ? b->sig : scheme_binding_title(q.arena, b));
        }
    }
    if (list.prefix.len)
        for (const SchemeVocabEntry *e = SchemeVocabBegin(); e != SchemeVocabEnd(); e++) {
            StrView name = sv_from_cstr(e->name);
            if (!sv_starts_with(name, list.prefix)) continue;
            StrView module = sv_from_cstr(e->module);
            if (!((d->guile_visible || !d->modules.len) && sv_eq_cstr(module, "guile")) &&
                !scheme_has(d->modules, module))
                continue;
            if (!suggest(&list, name)) continue;
            int kind = e->kind == SCHEME_VOCAB_SYNTAX ? 14 : e->kind == SCHEME_VOCAB_PROCEDURE ? 3 : 6;
            add_item(q.arena, &list, name, kind,
                     *e->signature ? sv_from_cstr(e->signature)
                                   : indexed_concat(q.arena, SV_LIT("("), module, SV_LIT(")")));
        }
    strmap_free(&list.seen);
    return list.items;
}
static SchemeDefDoc external_definition(IndexedQuery q, StrView name) {
    return scheme_find_definition(q.arena, q.doc->workspace, name, scheme_search_files(q));
}
IndexedHover indexed_hover(IndexedQuery q) {
    IndexedHover h = {0};
    int n = symbol_node(q);
    if (n < 0) return h;
    const SchemeNode *sym = scheme_at(&q.doc->read, n);
    h.range = to_lsp(sym->range);
    const Binding *b = binding_for(q.doc, n);
    if (b) {
        Str text = str_from_cstr("```scheme\n");
        str_append(&text, b->sig.len ? b->sig : b->name);
        str_append_cstr(&text, "\n```\n\n");
        if (b->doc.len) {
            str_append(&text, b->doc);
            str_append_cstr(&text, "\n\n");
        }
        str_push(&text, '*');
        str_append(&text, scheme_binding_title(q.arena, b));
        str_push(&text, '*');
        if (!b->scope) str_appendf(&text, " — line %d", b->range.line + 1);
        h.text = indexed_take(q.arena, &text);
    } else {
        Entries entries = vocabulary(q.arena, q.doc, sym->name);
        if (!entries.len) {
            SchemeDefDoc def = external_definition(q, sym->name);
            if (def.found)
                h.text = scheme_def_markdown(q.arena, def);
            else
                entries = vocabulary(q.arena, NULL, sym->name);
        }
        if (entries.len) h.text = vocab_text(q.arena, entries, true);
    }
    h.found = h.text.len > 0;
    return h;
}

static IndexedStrings split_signature(Arena *a, StrView sig) {
    IndexedStrings params = {0};
    if (sig.len < 2 || sig.ptr[0] != '(') return params;
    bool first = true;
    size_t start = 1;
    int depth = 0;
    for (size_t i = 1; i <= sig.len; i++) {
        char c = i == sig.len ? ' ' : sig.ptr[i];
        if (c == '(' || c == '[') depth++;
        bool close = c == ')' || c == ']';
        if (!depth && (c == ' ' || close || i == sig.len)) {
            if (i > start) {
                StrView part = sv_sub(sig, start, i - start);
                if (!first && !sv_eq_cstr(part, ".") && part.ptr[0] != '#') arena_push(a, &params, part);
                first = false;
            }
            if (close) break;
            start = i + 1;
        }
        if (close) depth--;
    }
    return params;
}
IndexedSignature indexed_signature(IndexedQuery q) {
    IndexedSignature sh = {0};
    const SchemeNode *list = NULL;
    const SchemeReadResult *read = &q.doc->read;
    for (size_t i = 0; i < read->nodes.len; i++) {
        const SchemeNode *n = &read->nodes.items[i];
        SchemeRange r = n->range;
        if (n->kind != SCM_LIST || !pos_less(r.line, r.col, q.line, q.col)) continue;
        if (n->closed && !pos_less(q.line, q.col, r.end_line, r.end_col)) continue;
        if (!list || pos_less(list->range.line, list->range.col, r.line, r.col)) list = n;
    }
    if (!list || !list->kids.len) return sh;
    int id = list->kids.items[0];
    const SchemeNode *head = scheme_at(read, id);
    if (head->kind != SCM_SYMBOL || scheme_range_contains(head->range, q.line, q.col)) return sh;
    const Binding *b = binding_for(q.doc, id);
    if (b) {
        if (!b->sig.len) return sh;
        sh.label = b->sig;
        sh.documentation = b->doc;
    } else {
        Entries entries = vocabulary(q.arena, q.doc, head->name);
        for (size_t i = 0; i < entries.len && !sh.label.len; i++)
            sh.label = sv_from_cstr(entries.items[i]->signature);
        if (!sh.label.len) {
            SchemeDefDoc def = external_definition(q, head->name);
            sh.label = def.sig;
            sh.documentation = def.doc;
        }
    }
    if (!sh.label.len) return sh;
    sh.found = true;
    sh.params = split_signature(q.arena, sh.label);
    int active = 0;
    for (size_t i = 1; i < list->kids.len; i++) {
        SchemeRange r = scheme_at(read, list->kids.items[i])->range;
        if (pos_less(r.end_line, r.end_col, q.line, q.col)) active++;
    }
    if (sv_find(sh.label, SV_LIT(" . "), 0) != SV_NPOS && (size_t)active >= sh.params.len)
        active = sh.params.len ? (int)sh.params.len - 1 : 0;
    sh.active_param = active;
    return sh;
}
IndexedLocations indexed_definition(IndexedQuery q) {
    IndexedLocations items = {0};
    const Binding *b = binding_for(q.doc, symbol_node(q));
    if (b) arena_push(q.arena, &items, ((IndexedLocation){.range = to_lsp(b->range)}));
    return items;
}
static int by_reference(const void *left, const void *right, void *ctx) {
    (void)ctx;
    const IndexedReference *a = left, *b = right;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    return (a->range.col > b->range.col) - (a->range.col < b->range.col);
}
IndexedReferences indexed_references(IndexedQuery q) {
    IndexedReferences refs = {0};
    const Binding *b = binding_for(q.doc, symbol_node(q));
    if (!b) return refs;
    for (size_t i = 0; i < q.doc->occs.len; i++) {
        Occ o = q.doc->occs.items[i];
        if (o.binding >= 0 && &q.doc->bindings.items[o.binding] == b)
            arena_push(q.arena, &refs, ((IndexedReference){to_lsp(o.range), o.def}));
    }
    sort_stable(refs.items, refs.len, sizeof(IndexedReference), by_reference, NULL);
    return refs;
}
IndexedRenameTarget indexed_prepare_rename(IndexedQuery q) {
    IndexedRenameTarget t = {0};
    int n = symbol_node(q);
    if (!binding_for(q.doc, n)) return t;
    const SchemeNode *sym = scheme_at(&q.doc->read, n);
    SchemeRange r = sym->range;
    if (r.line != r.end_line ||
        !sv_eq(sv_sub(q.doc->lines.items[r.line], (size_t)r.col, (size_t)(r.end_col - r.col)), sym->name))
        return t;
    t.found = true;
    t.range = to_lsp(r);
    t.placeholder = sym->name;
    return t;
}
IndexedEdits indexed_rename(IndexedQuery q, StrView name, Str *error) {
    IndexedEdits edits = {0};
    if (!indexed_prepare_rename(q).found) {
        str_append_cstr(error, "no renameable symbol here");
        return edits;
    }
    bool ok = name.len && name.ptr[0] != '#' && !scheme_is_number(name);
    for (size_t i = 0; i < name.len; i++)
        if (!symbol_char(name.ptr[i]) || name.ptr[i] == '|') ok = false;
    if (ok) {
        SchemeReadResult r = scheme_read(name);
        const SchemeNode *sym = scheme_at(&r, r.top.len ? r.top.items[0] : -1);
        ok = !r.errors.len && r.top.len == 1 && sym->kind == SCM_SYMBOL && sv_eq(sym->name, name);
        scheme_read_free(&r);
    }
    if (!ok) {
        str_push(error, '\'');
        str_append(error, name);
        str_append_cstr(error, "' is not a plain Scheme symbol");
        return edits;
    }
    IndexedReferences refs = indexed_references(q);
    for (size_t i = 0; i < refs.len; i++)
        arena_push(q.arena, &edits, ((IndexedEdit){refs.items[i].range, name}));
    return edits;
}
