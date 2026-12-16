#include "swift_lsp_resolve.h"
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
        case DK_CLASS:
        case DK_ACTOR: return COMP_CLASS;
        case DK_STRUCT: return COMP_STRUCT;
        case DK_ENUM: return COMP_ENUM;
        case DK_PROTOCOL: return COMP_INTERFACE;
        case DK_EXTENSION: return COMP_MODULE;
        case DK_FUNC:
        case DK_MACRO: return !d->container.len ? COMP_FUNCTION : COMP_METHOD;
        case DK_INIT: return COMP_CONSTRUCTOR;
        case DK_DEINIT: return COMP_METHOD;
        case DK_SUBSCRIPT: return COMP_METHOD;
        case DK_VAR: return !d->container.len ? COMP_VARIABLE : COMP_PROPERTY;
        case DK_LET: return !d->container.len ? COMP_CONSTANT : COMP_PROPERTY;
        case DK_CASE: return COMP_ENUMMEMBER;
        case DK_TYPEALIAS:
        case DK_ASSOCIATEDTYPE: return COMP_TYPEPARAMETER;
        case DK_IMPORT: return COMP_MODULE;
    }
    return COMP_TEXT;
}

static int symbol_kind(const Decl *d) {
    switch (d->kind) {
        case DK_CLASS:
        case DK_ACTOR: return SYM_CLASS;
        case DK_STRUCT: return SYM_STRUCT;
        case DK_ENUM: return SYM_ENUM;
        case DK_PROTOCOL: return SYM_INTERFACE;
        case DK_EXTENSION: return SYM_NAMESPACE;
        case DK_FUNC:
        case DK_MACRO: return !d->container.len ? SYM_FUNCTION : SYM_METHOD;
        case DK_INIT:
        case DK_DEINIT: return SYM_CONSTRUCTOR;
        case DK_SUBSCRIPT: return SYM_METHOD;
        case DK_VAR: return !d->container.len ? SYM_VARIABLE : SYM_PROPERTY;
        case DK_LET: return !d->container.len ? SYM_CONSTANT : SYM_PROPERTY;
        case DK_CASE: return SYM_ENUMMEMBER;
        case DK_TYPEALIAS:
        case DK_ASSOCIATEDTYPE: return SYM_TYPEPARAMETER;
        case DK_IMPORT: return SYM_MODULE;
    }
    return SYM_VARIABLE;
}

static const char *const kKeywords[] = {"associatedtype",
                                        "actor",
                                        "as",
                                        "async",
                                        "await",
                                        "break",
                                        "case",
                                        "catch",
                                        "class",
                                        "continue",
                                        "default",
                                        "defer",
                                        "deinit",
                                        "do",
                                        "else",
                                        "enum",
                                        "extension",
                                        "fallthrough",
                                        "false",
                                        "fileprivate",
                                        "final",
                                        "for",
                                        "func",
                                        "guard",
                                        "if",
                                        "import",
                                        "in",
                                        "init",
                                        "inout",
                                        "internal",
                                        "is",
                                        "lazy",
                                        "let",
                                        "mutating",
                                        "nil",
                                        "open",
                                        "override",
                                        "private",
                                        "protocol",
                                        "public",
                                        "repeat",
                                        "rethrows",
                                        "return",
                                        "self",
                                        "Self",
                                        "some",
                                        "static",
                                        "struct",
                                        "subscript",
                                        "super",
                                        "switch",
                                        "throw",
                                        "throws",
                                        "true",
                                        "try",
                                        "typealias",
                                        "var",
                                        "weak",
                                        "where",
                                        "while",
                                        NULL};

static const char *const kLibraryTypes[] = {
    "String", "Int",      "Double", "Float",  "Bool",       "Character",    "Array",      "Dictionary",
    "Set",    "Optional", "Int32",  "Int64",  "UInt",       "UInt8",        "Substring",  "Error",
    "Result", "Range",    "Void",   "Any",    "AnyObject",  "print",        "debugPrint", "abs",
    "min",    "max",      "zip",    "stride", "fatalError", "precondition", "assert",     NULL};

IndexedOutline indexed_outline(IndexedQuery q) {
    IndexedOutline out = {0};
    Decls ds = q.doc->decls->decls;
    for (size_t i = 0; i < ds.len; i++) {
        const Decl *d = &ds.items[i];
        if (d->kind == DK_IMPORT || d->depth < 0) continue;
        int depth = d->container.len ? 1 : 0;
        for (size_t j = 0; j < d->container.len; j++)
            if (d->container.ptr[j] == '.') depth++;
        IndexedOutlineRow row = {sv_from_cstr(kind_word(d->kind)),
                                 d->name,
                                 qualified(q.arena, d),
                                 d->signature,
                                 first_sentence(q.arena, d->doc),
                                 d->line,
                                 depth};
        arena_push(q.arena, &out, row);
    }
    return out;
}
IndexedSymbols indexed_symbols(IndexedQuery q) {
    IndexedSymbols out = {0};
    Decls ds = q.doc->decls->decls;
    IndexedStrings lines = q.doc->lines;
    StrMap scopes;
    strmap_init(&scopes, sizeof(int));
    for (size_t i = 0; i < ds.len; i++) {
        const Decl *d = &ds.items[i];
        if (d->kind == DK_IMPORT || d->depth < 0) continue;
        bool ext = d->kind == DK_EXTENSION;
        StrView name = ext ? indexed_concat(q.arena, SV_LIT("extension "), d->name) : d->name;
        int end = d->body_end_line >= 0 ? d->body_end_line : d->line;
        int col = (int)lines.items[(size_t)end < lines.len ? (size_t)end : lines.len - 1].len;
        int *parent = strmap_get(&scopes, d->container);
        IndexedSymbol s = {name,
                           d->signature,
                           symbol_kind(d),
                           {d->line, 0, end, col},
                           {d->line, d->col, d->line, d->end_col},
                           parent ? *parent : -1};
        if (is_nominal(d->kind) || ext)
            *(int *)strmap_put(&scopes, ext ? d->name : qualified(q.arena, d), NULL) = (int)out.len;
        arena_push(q.arena, &out, s);
    }
    strmap_free(&scopes);
    return out;
}
typedef struct {
    Arena *arena;
    IndexedCompletions out;
    StrMap seen;
    StrView prefix;
    int start, end;
} CompletionList;
static void offer(CompletionList *c, StrView label, StrView insert, int kind, StrView detail, StrView docs) {
    if (c->out.len >= 300 || c->prefix.len > label.len ||
        !sv_eq_ignore_ascii_case(sv_sub(label, 0, c->prefix.len), c->prefix))
        return;
    bool added;
    strmap_put(&c->seen, indexed_concat(c->arena, label, SV_LIT("\x01"), detail), &added);
    if (!added) return;
    IndexedCompletion item = {label, insert, kind, detail, render_doc(c->arena, docs), c->start, c->end};
    arena_push(c->arena, &c->out, item);
}
static void offer_decl(CompletionList *c, const Decl *d) {
    StrView name = d->kind == DK_INIT ? SV_LIT("init") : d->name, label = name;
    if (d->has_params && d->kind != DK_SUBSCRIPT) {
        Str s = str_from(name);
        str_push(&s, '(');
        for (size_t i = 0; i < d->params.len; i++) {
            str_append(&s, d->params.items[i].label);
            str_push(&s, ':');
        }
        str_push(&s, ')');
        label = indexed_take(c->arena, &s);
    }
    offer(c, label, name, completion_kind(d), d->signature, d->doc);
}
static void offer_members(CompletionList *c, Analyzer *a, Ty recv) {
    if (!recv.name.len) return;
    Refs ms = members_of(a, recv.name);
    for (size_t i = 0; i < ms.len; i++) {
        const Decl *d = decl_of(ms.items[i]);
        if (d->kind == DK_DEINIT || d->kind == DK_EXTENSION) continue;
        if (recv.meta) {
            if (!(d->is_static || d->kind == DK_CASE || d->kind == DK_INIT || is_type_kind(d->kind))) continue;
        } else if (d->is_static || d->kind == DK_INIT || d->kind == DK_SUBSCRIPT || is_type_kind(d->kind))
            continue;
        offer_decl(c, d);
    }
    if (recv.meta) return;
    StrView type = nominal_of(recv.name);
    for (const Builtin *b = builtins; b->type; b++)
        if (sv_eq_cstr(type, b->type)) {
            StrView name = sv_from_cstr(b->name);
            offer(c, name, name, b->func ? COMP_METHOD : COMP_PROPERTY, sv_from_cstr(b->sig), SV_LIT(""));
        }
}
IndexedCompletions indexed_completions(IndexedQuery q) {
    const IndexedDocument *doc = q.doc;
    if ((size_t)q.line >= doc->lines.len) return (IndexedCompletions){0};
    StrView line = doc->lines.items[q.line];
    int col = q.col<0 ? 0 : q.col>(int) line.len ? (int)line.len : q.col, start = col;
    while (start > 0 && is_ident_char((unsigned char)line.ptr[start - 1]))
        start--;
    bool inside;
    int at = token_at(doc, q.line, col ? col - 1 : 0, &inside);
    if (at >= 0 && inside) {
        Token t = doc->toks.items[at];
        if (is_comment(t) || (t.kind == SWIFT_TOK_STRING &&
                              (t.line != q.line || t.end_line != q.line || t.col + (int)t.text.len != col)))
            return (IndexedCompletions){0};
    }
    CompletionList c = {
        .arena = q.arena, .prefix = sv_sub(line, (size_t)start, (size_t)(col - start)), .start = start, .end = col};
    strmap_init(&c.seen, 1);
    Analyzer a = swift_analyzer(q.arena, doc->workspace, doc);
    int k = start - 1;
    while (k >= 0 && (line.ptr[k] == ' ' || line.ptr[k] == '\t'))
        k--;
    int dot = k >= 0 && line.ptr[k] == '.' ? token_at(doc, q.line, k, NULL) : -1;
    if (dot >= 0 && is_p(doc->toks.items[dot], ".")) {
        offer_members(&c, &a, receiver_type(&a, dot));
        strmap_free(&c.seen);
        return c.out;
    }
    size_t cur = doc->line_first_tok.items[q.line];
    while (cur < doc->toks.len) {
        Token t = doc->toks.items[cur];
        if (t.line != q.line || t.col >= col || t.kind == SWIFT_TOK_NEWLINE) break;
        cur++;
    }
    for (size_t i = 0; i < doc->locals.len; i++) {
        const Local *l = &doc->locals.items[i];
        if (cur <= l->scope_s || cur > l->scope_e || (!l->param && cur <= l->decl_tok)) continue;
        a.budget = 4000;
        offer(&c, l->name, l->name, COMP_VARIABLE, local_type(&a, l, 0).name, SV_LIT(""));
    }
    StrView self = enclosing_type(doc, cur);
    if (self.len) {
        Refs ms = members_of(&a, self);
        for (size_t i = 0; i < ms.len; i++) {
            const Decl *d = decl_of(ms.items[i]);
            if (d->kind != DK_INIT && d->kind != DK_DEINIT) offer_decl(&c, d);
        }
    }
    for (size_t i = 0; i < a.files.len && c.out.len < 300; i++) {
        const FileDecls *f = a.files.items[i];
        if (f != doc->decls && !c.prefix.len) continue;
        for (size_t j = 0; j < f->decls.len && c.out.len < 300; j++) {
            const Decl *d = &f->decls.items[j];
            if (d->kind != DK_IMPORT && d->kind != DK_EXTENSION && (!d->container.len || is_type_kind(d->kind)))
                offer_decl(&c, d);
        }
    }
    for (int lib = 0; lib < 2; lib++) {
        const char *const *words = lib ? kLibraryTypes : kKeywords;
        for (size_t i = 0; words[i]; i++) {
            StrView w = sv_from_cstr(words[i]);
            int kind = !lib ? COMP_KEYWORD : islower((unsigned char)w.ptr[0]) ? COMP_FUNCTION : COMP_STRUCT;
            offer(&c, w, w, kind, SV_LIT(""), SV_LIT(""));
        }
    }
    strmap_free(&c.seen);
    return c.out;
}
