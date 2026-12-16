#include "ada_lsp_resolve.h"
#include "base/sort.h"
struct Attribute {
    const char *name;
    const char *doc;
};

static const struct Attribute attributes[] = {
    {"Access", "An access value designating the object or subprogram (accessibility checked)."},
    {"Address", "The address of the object (System.Address)."},
    {"Adjacent", "The machine number next to X towards Towards."},
    {"Aft", "The number of decimal digits after the point a fixed-point type needs."},
    {"Alignment", "The alignment of the object or type, in storage units."},
    {"Ceiling", "The smallest integral value not below X."},
    {"Class", "The class-wide type of a tagged type (T'Class)."},
    {"Component_Size", "The size in bits of the array's components."},
    {"Constrained", "Whether the object's discriminants are fixed."},
    {"Count", "The number of calls queued on an entry."},
    {"Digits", "The number of decimal digits of a floating-point type."},
    {"Enum_Rep", "The representation of an enumeration value (GNAT)."},
    {"Enum_Val", "The enumeration value with a representation (GNAT)."},
    {"First", "The first value of a scalar type, or the first index of an array."},
    {"Floor", "The largest integral value not above X."},
    {"Identity", "The identity of an exception or task."},
    {"Image", "The value as a String (T'Image (X), or X'Image in Ada 2012 and later)."},
    {"Img", "The value as a String (GNAT: X'Img)."},
    {"Last", "The last value of a scalar type, or the last index of an array."},
    {"Length", "The number of elements of an array (of a dimension: A'Length (2))."},
    {"Machine", "X rounded to a machine number."},
    {"Max", "The greater of two values: T'Max (A, B)."},
    {"Min", "The smaller of two values: T'Min (A, B)."},
    {"Mod", "X reduced modulo the modulus of a modular type."},
    {"Modulus", "The modulus of a modular type."},
    {"Pos", "The position number of an enumeration or integer value."},
    {"Pred", "The predecessor of a scalar value."},
    {"Range", "The index range of an array (A'Range), or the range of a scalar type."},
    {"Reduce", "The reduction of the values with a function and an initial value (Ada 2022)."},
    {"Remainder", "The remainder of X by Y, rounded to nearest."},
    {"Round", "X rounded to the nearest value of a fixed-point type."},
    {"Rounding", "X rounded to the nearest integral value, halves away from zero."},
    {"Size", "The size in bits of the object or type."},
    {"Small", "The small of a fixed-point type."},
    {"Storage_Size", "The storage reserved for an access type's pool or a task."},
    {"Succ", "The successor of a scalar value."},
    {"Tag", "The tag of a tagged object or type."},
    {"Terminated", "Whether the task has terminated."},
    {"Truncation", "X with its fractional part dropped."},
    {"Unchecked_Access", "An access value designating the object, without the accessibility check."},
    {"Unrestricted_Access", "An access value without any check (GNAT)."},
    {"Val", "The enumeration or integer value with a position number."},
    {"Valid", "Whether the object holds a valid value of its subtype."},
    {"Value", "The value a String denotes (T'Value (\"42\"))."},
    {"Wide_Image", "The value as a Wide_String."},
    {"Wide_Wide_Image", "The value as a Wide_Wide_String."},
    {"Width", "The longest 'Image of the type's values."},
};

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
    COMP_EVENT = 23,
    COMP_TYPEPARAMETER = 25,
};
enum {
    SYM_FILE = 1,
    SYM_MODULE = 2,
    SYM_NAMESPACE = 3,
    SYM_PACKAGE = 4,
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
    SYM_EVENT = 24,
    SYM_OPERATOR = 25,
    SYM_TYPEPARAMETER = 26,
};
static int completion_kind(const Decl *d) {
    switch (d->kind) {
        case DK_PACKAGE:
        case DK_INSTANCE: return COMP_MODULE;
        case DK_TASK:
        case DK_PROTECTED: return COMP_CLASS;
        case DK_TYPE:
            if (sv_eq_cstr(d->def, "record")) return COMP_STRUCT;
            if (sv_eq_cstr(d->def, "enum")) return COMP_ENUM;
            if (sv_eq_cstr(d->def, "interface")) return COMP_INTERFACE;
            return COMP_CLASS;
        case DK_SUBTYPE: return COMP_CLASS;
        case DK_PROCEDURE:
        case DK_FUNCTION: return !d->first.len ? COMP_FUNCTION : COMP_METHOD;
        case DK_ENTRY: return COMP_METHOD;
        case DK_COMPONENT: return COMP_FIELD;
        case DK_OBJECT: return COMP_VARIABLE;
        case DK_CONSTANT: return COMP_CONSTANT;
        case DK_EXCEPTION: return COMP_EVENT;
        case DK_VALUE: return COMP_ENUMMEMBER;
    }
    return COMP_TEXT;
}

static int symbol_kind(const Decl *d) {
    switch (d->kind) {
        case DK_PACKAGE:
        case DK_INSTANCE: return SYM_PACKAGE;
        case DK_TASK:
        case DK_PROTECTED: return SYM_CLASS;
        case DK_TYPE:
            if (sv_eq_cstr(d->def, "record")) return SYM_STRUCT;
            if (sv_eq_cstr(d->def, "enum")) return SYM_ENUM;
            if (sv_eq_cstr(d->def, "interface")) return SYM_INTERFACE;
            return SYM_CLASS;
        case DK_SUBTYPE: return SYM_TYPEPARAMETER;
        case DK_PROCEDURE:
        case DK_FUNCTION: return d->member ? SYM_METHOD : SYM_FUNCTION;
        case DK_ENTRY: return SYM_METHOD;
        case DK_COMPONENT: return SYM_FIELD;
        case DK_OBJECT: return SYM_VARIABLE;
        case DK_CONSTANT: return SYM_CONSTANT;
        case DK_EXCEPTION: return SYM_EVENT;
        case DK_VALUE: return SYM_ENUMMEMBER;
    }
    return SYM_VARIABLE;
}

static const char *outline_kind(const Decl *d) {
    if (d->kind == DK_TYPE && sv_eq_cstr(d->def, "record")) return "record";
    if (d->kind == DK_TYPE && sv_eq_cstr(d->def, "enum")) return "enum";
    return ada_kind_word(d->kind);
}

IndexedOutline indexed_outline(IndexedQuery q) {
    IndexedOutline out = {0};
    Decls ds = q.doc->decls->decls;
    for (size_t i = 0; i < ds.len; i++) {
        const Decl *d = &ds.items[i];
        IndexedOutlineRow row = {sv_from_cstr(outline_kind(d)),
                                 d->name,
                                 ada_qualified(q.arena, d),
                                 d->signature,
                                 ada_first_sentence(q.arena, d->doc),
                                 d->line,
                                 d->depth};
        arena_push(q.arena, &out, row);
    }
    return out;
}
IndexedSymbols indexed_symbols(IndexedQuery q) {
    IndexedSymbols out = {0};
    Decls ds = q.doc->decls->decls;
    StrMap scopes;
    strmap_init(&scopes, sizeof(int));
    for (size_t i = 0; i < ds.len; i++) {
        const Decl *d = &ds.items[i];
        int end = d->end_line > d->line ? d->end_line : d->line;
        int col = (size_t)end < q.doc->lines.len ? (int)q.doc->lines.items[end].len : d->end_col;
        if (end == d->line && col < d->end_col) col = d->end_col;
        int *parent = strmap_get(&scopes, d->kind == DK_VALUE ? d->enum_of : d->container);
        IndexedSymbol s = {d->name,
                           d->signature,
                           symbol_kind(d),
                           {d->line, 0, end, col},
                           {d->line, d->col, d->line, d->end_col},
                           parent ? *parent : -1};
        if (ada_package_kind(d->kind) || ada_type_kind(d->kind) || ada_subprogram_kind(d->kind))
            *(int *)strmap_put(&scopes, ada_key(q.arena, d), NULL) = (int)i;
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
static void offer(CompletionList *c, StrView label, int kind, StrView detail, StrView docs, const Decl *d) {
    if (c->out.len >= 400 || c->prefix.len > label.len ||
        !sv_eq_ignore_ascii_case(sv_sub(label, 0, c->prefix.len), c->prefix))
        return;
    bool added;
    strmap_put(&c->seen, indexed_concat(c->arena, indexed_lower(c->arena, label), SV_LIT("\x01"), detail), &added);
    if (!added) return;
    IndexedCompletion item = {label,    label, kind, detail, d ? ada_render_doc(c->arena, d->doc) : docs,
                              c->start, c->end};
    arena_push(c->arena, &c->out, item);
}
static void offer_decl(CompletionList *c, const Decl *d) {
    offer(c, d->name, completion_kind(d), d->signature, SV_LIT(""), d);
}
IndexedCompletions indexed_completions(IndexedQuery q) {
    const IndexedDocument *doc = q.doc;
    if ((size_t)q.line >= doc->lines.len) return (IndexedCompletions){0};
    StrView line = doc->lines.items[q.line];
    int col = q.col<0 ? 0 : q.col>(int) line.len ? (int)line.len : q.col, start = col;
    while (start > 0 && ada_ident_char((unsigned char)line.ptr[start - 1]))
        start--;
    bool inside;
    int at = token_at(doc, q.line, col ? col - 1 : 0, &inside);
    if (at >= 0 && inside) {
        Token t = doc->toks.items[at];
        bool literal = t.kind == TK_STRING || t.kind == TK_CHAR;
        if (t.kind == TK_COMMENT || (literal && (t.col + (int)t.text.len != col || t.text.len <= 1)))
            return (IndexedCompletions){0};
    }
    CompletionList c = {
        .arena = q.arena, .prefix = sv_sub(line, (size_t)start, (size_t)(col - start)), .start = start, .end = col};
    strmap_init(&c.seen, 1);
    Analyzer a = ada_analyzer(q.arena, doc->workspace, doc);
    int k = start - 1;
    while (k >= 0 && (line.ptr[k] == ' ' || line.ptr[k] == '\t'))
        k--;
    if (k >= 0 && line.ptr[k] == '\'') {
        int tick = token_at(doc, q.line, k, &inside);
        if (tick >= 0 && doc->toks.items[tick].kind == TK_PUNCT) {
            for (size_t i = 0; i < sizeof(attributes) / sizeof(*attributes); i++)
                offer(&c, sv_from_cstr(attributes[i].name), COMP_PROPERTY, SV_LIT("attribute"),
                      sv_from_cstr(attributes[i].doc), NULL);
        }
    } else if (k >= 0 && line.ptr[k] == '.' && !(k > 0 && line.ptr[k - 1] == '.')) {
        int dot = token_at(doc, q.line, k, &inside), dk = dot < 0 ? -1 : doc->tok2sig.items[dot];
        if (dk >= 1) {
            Ty recv = type_of(&a, dk - 1, 0);
            if (ty_ok(recv)) {
                Refs members = members_of(&a, recv);
                // Package literals follow all other members.
                for (int pass = 0; pass <= (int)(recv.pkg.len != 0); pass++)
                    for (size_t i = 0; i < members.len; i++) {
                        const Decl *d = decl_of(members.items[i]);
                        if ((d->kind == DK_VALUE && recv.pkg.len) == pass) offer_decl(&c, d);
                    }
            }
        }
    } else {
        size_t cur = doc->line_first_tok.items[q.line];
        while (cur < doc->toks.len) {
            Token t = doc->toks.items[cur];
            if (t.line != q.line || t.col >= col || t.kind == TK_NEWLINE) break;
            cur++;
        }
        for (size_t i = 0; i < doc->locals.len; i++) {
            Local l = doc->locals.items[i];
            if (cur >= l.scope_s && cur <= l.scope_e) offer(&c, l.name, COMP_VARIABLE, l.type, SV_LIT(""), NULL);
        }
        for (size_t i = 0; i < a.files.len && c.out.len < 400; i++) {
            const FileDecls *f = a.files.items[i];
            bool own = f == doc->decls;
            if (!own && !c.prefix.len) continue;
            for (size_t j = 0; j < f->decls.len && c.out.len < 400; j++) {
                const Decl *d = &f->decls.items[j];
                if (!d->member && (own || (!d->body && visible(&a, f, d)))) offer_decl(&c, d);
            }
        }
        for (size_t i = 0; ada_keywords[i]; i++)
            offer(&c, sv_from_cstr(ada_keywords[i]), COMP_KEYWORD, SV_LIT(""), SV_LIT(""), NULL);
    }
    strmap_free(&c.seen);
    return c.out;
}

static void markdown(Arena *a, Str *out, const Decl *d) {
    str_append_cstr(out, "```ada\n");
    str_append(out, d->signature);
    str_append_cstr(out, "\n```");
    if (d->kind == DK_VALUE) {
        str_append_cstr(out, "\n\n*literal of* `");
        str_append(out, d->type);
        str_push(out, '`');
    } else if (d->display_container.len) {
        str_appendf(out, "\n\n*%s %s* `", ada_kind_word(d->kind), d->member ? "of" : "in");
        str_append(out, d->display_container);
        str_push(out, '`');
    }
    StrView md = ada_render_doc(a, d->doc);
    if (md.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, md);
    }
}
static int doc_rank(const Decl *d) {
    return ada_package_kind(d->kind) ? 0 : ada_type_kind(d->kind) ? 1 : 2;
}
static int compare_docs(const void *l, const void *r, void *ctx) {
    (void)ctx;
    return doc_rank(decl_of(*(const Ref *)l)) - doc_rank(decl_of(*(const Ref *)r));
}
static Refs select_members(Analyzer *x, Refs candidates, StrView last) {
    Refs hits = {0};
    for (size_t i = 0; i < candidates.len; i++) {
        Ref r = candidates.items[i];
        if (sv_eq(decl_of(r)->lname, last)) arena_push(x->arena, &hits, r);
    }
    return hits;
}
static Refs lookup_docs(Analyzer *x, StrView prefix, StrView last, int depth) {
    Refs hits = {0};
    if (!prefix.len) {
        Refs all = named(x, last);
        for (size_t i = 0; i < all.len; i++)
            if (!decl_of(all.items[i])->body) arena_push(x->arena, &hits, all.items[i]);
        return hits.len ? hits : all;
    }
    StrView key = package_key(x, prefix, 0);
    if (key.len) hits = select_members(x, members_of_package(x, key), last);
    if (!hits.len) hits = select_members(x, members_of_type(x, prefix), last);
    if (!hits.len && x->doc && depth < 16 && sv_find_char(prefix, '.', 0) == SV_NPOS) {
        StrView type = {0};
        for (size_t i = 0; i < x->doc->locals.len; i++) {
            Local l = x->doc->locals.items[i];
            if (sv_eq(l.lname, prefix) && l.type.len) type = l.type;
        }
        StrView next = ada_nominal(x->arena, type);
        if (next.len && !sv_eq(next, prefix)) return lookup_docs(x, next, last, depth + 1);
    }
    return hits;
}
Str indexed_doc_for(IndexedWorkspace *w, StrView name, const IndexedDocument *doc) {
    Arena a = {0};
    Str out = {0};
    name = sv_trim(sv_sub(name, 0, sv_find_char(name, '(', 0)));
    if (!name.len) return out;
    Analyzer x = ada_analyzer(&a, w, doc);
    name = indexed_lower(&a, name);
    Refs hits = lookup_docs(&x, ada_prefix(name), ada_last_segment(name), 0);
    sort_stable(hits.items, hits.len, sizeof(Ref), compare_docs, NULL);
    StrMap listed;
    strmap_init(&listed, 1);
    for (size_t i = 0; i < hits.len && i < 12; i++) {
        const Decl *d = decl_of(hits.items[i]);
        if (i) str_append_cstr(&out, "\n\n---\n\n");
        markdown(&a, &out, d);
        Refs ms = {0};
        if (ada_package_kind(d->kind) && !d->body) {
            StrView key = d->kind == DK_INSTANCE ? package_key(&x, indexed_lower(&a, d->type), 0) : ada_key(&a, d);
            if (key.len) ms = members_of_package(&x, key);
        } else if (ada_type_kind(d->kind)) {
            StrView key = ada_key(&a, d);
            bool added;
            strmap_put(&listed, key, &added);
            if (added) ms = members_of_type(&x, key);
        }
        if (ms.len) str_append_cstr(&out, "\n\n**Members**\n\n");
        for (size_t j = 0; j < ms.len && j < 300; j++) {
            const Decl *m = decl_of(ms.items[j]);
            StrView brief = ada_first_sentence(&a, m->doc);
            str_append_cstr(&out, "- `");
            str_append(&out, m->signature);
            str_push(&out, '`');
            if (brief.len) {
                str_append_cstr(&out, " — ");
                str_append(&out, brief);
            }
            str_push(&out, '\n');
        }
    }
    while (out.len && out.ptr[out.len - 1] == '\n')
        str_truncate(&out, out.len - 1);
    strmap_free(&listed);
    arena_free(&a);
    return out;
}
static IndexedRange token_range(Token t) {
    return (IndexedRange){t.line, t.col, t.line, t.col + (int)t.text.len};
}
static void rank_at(Analyzer *x, int k, Refs *refs, bool hover) {
    bool prefixed = is_prefix_call(x, k, 0), call = sv_eq_cstr(raw(x, k + 1), "(");
    int nargs = call ? arg_count(x, k + 1) : hover ? 0 : -1;
    if (prefixed && (hover || nargs >= 0)) nargs++;
    rank(refs, nargs, !prefixed && call ? first_arg_type(x, k + 1, 0) : SV_LIT(""));
}
IndexedHover indexed_hover(IndexedQuery q) {
    IndexedHover out = {0};
    int k = name_at(q.doc, q.line, q.col);
    if (k < 0) return out;
    out.range = token_range(token_at_sig(q.doc, k));
    Analyzer a = ada_analyzer(q.arena, q.doc->workspace, q.doc);
    if (sv_eq_cstr(raw(&a, k - 1), "'")) {
        for (size_t i = 0; i < sizeof(attributes) / sizeof(*attributes); i++) {
            StrView name = sv_from_cstr(attributes[i].name);
            if (!sv_eq_ignore_ascii_case(name, word(&a, k))) continue;
            out.text = indexed_concat(q.arena, SV_LIT("```ada\n'"), name, SV_LIT("\n```\n\n"),
                                      sv_from_cstr(attributes[i].doc));
            out.found = true;
            break;
        }
        return out;
    }
    Resolved r = resolve_at(&a, k);
    if (r.local) {
        out.text =
            indexed_concat(q.arena, SV_LIT("```ada\n"), r.local->name, r.type.len ? SV_LIT(" : ") : SV_LIT(""), r.type,
                           SV_LIT("\n```"), r.type.len && r.local->param ? SV_LIT("\n\n*parameter*") : SV_LIT(""));
        out.found = true;
        return out;
    }
    if (!r.decls.len) return out;
    rank_at(&a, k, &r.decls, true);
    Str text = {0};
    for (size_t i = 0; i < r.decls.len && i < 3; i++) {
        const Decl *d = decl_of(r.decls.items[i]);
        if (i) str_append_cstr(&text, "\n\n---\n\n");
        markdown(q.arena, &text, d);
        if (!i && ada_subprogram_kind(d->kind)) {
            size_t more = 0;
            for (size_t j = 1; j < r.decls.len; j++)
                if (ada_subprogram_kind(decl_of(r.decls.items[j])->kind)) more++;
            if (more) {
                str_appendf(&text, "\n\n(+%zu more overload%s)", more, more == 1 ? "" : "s");
                break;
            }
        }
    }
    out.found = true;
    out.text = indexed_take(q.arena, &text);
    return out;
}

IndexedSignature indexed_signature(IndexedQuery q) {
    IndexedSignature sh = {0};
    if ((size_t)q.line >= q.doc->lines.len) return sh;
    Analyzer a = ada_analyzer(q.arena, q.doc->workspace, q.doc);
    int last = -1;
    for (int i = 0; i < count_sig(&a); i++) {
        Token t = token_at_sig(q.doc, i);
        if (t.line > q.line || (t.line == q.line && t.col >= q.col)) break;
        last = i;
    }
    int depth = 0, commas = 0, open = -1;
    StrView arg = {0};
    for (int k = last; k >= 0 && last - k < 3000; k--) {
        StrView t = word(&a, k);
        if (sv_eq_cstr(t, ")") || sv_eq_cstr(t, "]")) depth++;
        if (sv_eq_cstr(t, "(") || sv_eq_cstr(t, "[")) {
            if (!depth) {
                if (sv_eq_cstr(t, "(")) open = k;
                break;
            }
            depth--;
        }
        if (depth) continue;
        if (sv_eq_cstr(t, ",")) commas++;
        if (!commas && sv_eq_cstr(t, "=>") && is_name(&a, k - 1)) arg = word(&a, k - 1);
        if (sv_eq_cstr(t, ";") || sv_eq_cstr(t, "begin") || sv_eq_cstr(t, "then") || sv_eq_cstr(t, "loop") ||
            sv_eq_cstr(t, "is"))
            break;
    }
    if (open < 1 || !is_name(&a, open - 1)) return sh;
    size_t skip = is_prefix_call(&a, open - 1, 0) ? 1 : 0;
    Refs fns = decls_at(&a, open - 1, 0);
    size_t count = 0, needed = (size_t)commas + skip;
    const Decl *best = NULL;
    for (size_t i = 0; i < fns.len; i++) {
        const Decl *d = decl_of(fns.items[i]);
        if (!ada_subprogram_kind(d->kind) || !d->has_params) continue;
        count++;
        if (!best || (best->params.len <= needed && d->params.len > needed)) best = d;
    }
    if (!best) return sh;
    Str label = str_from(best->name);
    str_append_cstr(&label, " (");
    int active = commas;
    for (size_t i = skip; i < best->params.len; i++) {
        Param p = best->params.items[i];
        if (arg.len && sv_eq_ignore_ascii_case(arg, p.name)) active = (int)(i - skip);
        StrView text = ada_param_text(q.arena, p);
        if (i > skip) str_append_cstr(&label, "; ");
        str_append(&label, text);
        arena_push(q.arena, &sh.params, text);
    }
    str_push(&label, ')');
    if (best->kind == DK_FUNCTION) {
        str_append_cstr(&label, " return ");
        str_append(&label, best->type);
    }
    sh.label = indexed_take(q.arena, &label);
    sh.documentation = ada_render_doc(q.arena, best->doc);
    if (count > 1) {
        Str docs = str_from(sh.documentation);
        str_appendf(&docs, "%s(%zu overloads)", docs.len ? "\n\n" : "", count);
        sh.documentation = indexed_take(q.arena, &docs);
    }
    sh.active_param = !sh.params.len ? 0 : active >= (int)sh.params.len ? (int)sh.params.len - 1 : active;
    sh.found = true;
    return sh;
}
IndexedLocations indexed_definition(IndexedQuery q) {
    IndexedLocations out = {0};
    int k = name_at(q.doc, q.line, q.col);
    if (k < 0) return out;
    Analyzer a = ada_analyzer(q.arena, q.doc->workspace, q.doc);
    int site = decl_at_site(q.doc, k);
    Refs refs;
    if (site >= 0)
        refs = counterparts(&a, q.doc->decls, &q.doc->decls->decls.items[site]);
    else {
        Resolved r = resolve_at(&a, k);
        if (r.local) {
            IndexedLocation loc = {SV_LIT(""), token_range(q.doc->toks.items[r.local->decl_tok])};
            arena_push(q.arena, &out, loc);
            return out;
        }
        refs = r.decls;
        rank_at(&a, k, &refs, false);
    }
    for (size_t i = 0; i < refs.len; i++) {
        Ref ref = refs.items[i];
        if (site < 0 && ref.file->builtin) continue;
        const Decl *d = decl_of(ref);
        IndexedLocation loc = {ref.file == q.doc->decls ? SV_LIT("") : ref.file->path,
                               {d->line, d->col, d->line, d->end_col}};
        arena_push(q.arena, &out, loc);
        if (site < 0 && out.len >= 12) break;
    }
    return out;
}
IndexedReferences indexed_references(IndexedQuery q) {
    IndexedReferences out = {0};
    int k = name_at(q.doc, q.line, q.col);
    if (k < 0) return out;
    Analyzer a = ada_analyzer(q.arena, q.doc->workspace, q.doc);
    const Local *target = resolve_at(&a, k).local;
    StrView name = word(&a, k);
    for (int i = 0; i < count_sig(&a); i++) {
        if (!sv_eq(word(&a, i), name) || !is_name(&a, i)) continue;
        size_t tok = tok_of(&a, i);
        bool dot = i >= 2 && sv_eq_cstr(raw(&a, i - 1), ".");
        if (dot ? target != NULL : local_at(&a, tok, name) != target) continue;
        IndexedReference ref = {token_range(q.doc->toks.items[tok]),
                                decl_at_site(q.doc, i) >= 0 || (target && tok == target->decl_tok)};
        arena_push(q.arena, &out, ref);
    }
    return out;
}
IndexedRenameTarget indexed_prepare_rename(IndexedQuery q) {
    IndexedRenameTarget result = {0};
    int k = name_at(q.doc, q.line, q.col);
    if (k < 0) return result;
    Analyzer a = ada_analyzer(q.arena, q.doc->workspace, q.doc);
    Token t = token_at_sig(q.doc, k);
    if (ada_reserved(t.text) || sv_eq_cstr(raw(&a, k - 1), "'")) return result;
    Resolved r = resolve_at(&a, k);
    bool own = r.local != NULL;
    for (size_t i = 0; i < r.decls.len; i++)
        if (r.decls.items[i].file == q.doc->decls) own = true;
    if (own) result = (IndexedRenameTarget){true, token_range(t), t.text};
    return result;
}
IndexedEdits indexed_rename(IndexedQuery q, StrView name, Str *error) {
    IndexedEdits edits = {0};
    str_clear(error);
    bool ok = name.len && isalpha((unsigned char)name.ptr[0]);
    for (size_t i = 0; i < name.len && ok; i++) {
        ok = ada_ident_char((unsigned char)name.ptr[i]);
        if (name.ptr[i] == '_' && (i + 1 == name.len || name.ptr[i + 1] == '_')) ok = false;
    }
    if (!ok || ada_reserved(name)) {
        str_append_cstr(error, "not an Ada identifier: ");
        str_append(error, name);
        return edits;
    }
    if (!indexed_prepare_rename(q).found) {
        str_append_cstr(error, "nothing to rename here (declared outside this file?)");
        return edits;
    }
    IndexedReferences refs = indexed_references(q);
    for (size_t i = 0; i < refs.len; i++) {
        IndexedEdit edit = {refs.items[i].range, name};
        arena_push(q.arena, &edits, edit);
    }
    return edits;
}
