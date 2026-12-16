// The editor-facing features share the C reader and lexical analysis.
#include "clojure_lsp_analysis.h"
#include "base/sort.h"
#include "base/thread.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    StrMap names;
    ARRAY(const CljCoreName *) public_vars;
} Namespace;
static StrMap vocabulary;
static Once initialized = ONCE_INIT;
static void index_core(void) {
    strmap_init(&vocabulary, sizeof(Namespace));
    size_t n;
    const CljCoreName *names = CljCoreNames(&n);
    for (size_t i = 0; i < n; i++) {
        const CljCoreName *v = &names[i];
        bool added;
        Namespace *ns = strmap_put(&vocabulary, sv_from_cstr(v->ns), &added);
        if (added) {
            *ns = (Namespace){0};
            strmap_init(&ns->names, sizeof v);
        }
        *(const CljCoreName **)strmap_put(&ns->names, sv_from_cstr(v->name), NULL) = v;
        if (*v->ns && !v->is_private) array_push(&ns->public_vars, v);
    }
}
const CljCoreName *clj_lsp_core_var(StrView ns, StrView name) {
    once_run(&initialized, index_core);
    const Namespace *space = strmap_get(&vocabulary, ns);
    const CljCoreName *const *v = space ? strmap_get(&space->names, name) : NULL;
    return v ? *v : NULL;
}
const CljCoreName *const *clj_lsp_namespace_vars(StrView ns, size_t *count) {
    once_run(&initialized, index_core);
    const Namespace *space = strmap_get(&vocabulary, ns);
    *count = space ? space->public_vars.len : 0;
    return space ? space->public_vars.items : NULL;
}

void clj_project_init(CljProject *p) {
    *p = (CljProject){0};
    strmap_init(&p->ns_paths, sizeof(Str));
}
static void free_var(CljProjectVar *v) {
    str_free(&v->ns);
    str_free(&v->name);
    str_free(&v->arglists);
    str_free(&v->doc);
    str_free(&v->path);
}
void clj_project_free(CljProject *p) {
    for (size_t i = 0; i < p->vars.len; i++)
        free_var(&p->vars.items[i]);
    array_free(&p->vars);
    for (size_t i = 0; i < strmap_len(&p->ns_paths); i++)
        str_free(strmap_value_at(&p->ns_paths, i));
    strmap_free(&p->ns_paths);
}
static bool is(const char *kind, const char *value) {
    return strcmp(kind, value) == 0;
}
static const char *project_kind(const CljFileVar *v) {
    const char *k = v->kind;
    if (is(k, "defmacro") || is(k, "def-macro")) return "macro";
    if (!v->arglists.len && (is(k, "def") || is(k, "defonce") || is(k, "defprotocol") || is(k, "defrecord") ||
                             is(k, "deftype") || is(k, "definterface") || is(k, "defstruct")))
        return "var";
    return "function";
}
void clj_project_add_file(CljProject *p, StrView path, const StrView *lines, size_t count) {
    // Replace a file's entries even if it no longer has an ns form.
    size_t keep = 0;
    for (size_t i = 0; i < p->vars.len; i++) {
        CljProjectVar *v = &p->vars.items[i];
        if (sv_eq(str_view(&v->path), path))
            free_var(v);
        else
            p->vars.items[keep++] = *v;
    }
    p->vars.len = keep;
    for (size_t i = strmap_len(&p->ns_paths); i > 0; i--) {
        Str *previous = strmap_value_at(&p->ns_paths, i - 1);
        if (sv_eq(str_view(previous), path)) {
            str_free(previous);
            strmap_remove(&p->ns_paths, strmap_key_at(&p->ns_paths, i - 1), NULL);
        }
    }
    CljAnalysis a;
    clj_analyze(&a, lines, count, path, NULL);
    if (a.ns_form >= 0) {
        bool added;
        Str *stored = strmap_put(&p->ns_paths, a.ns_name, &added);
        if (!added) str_free(stored);
        *stored = str_from(path);
        for (size_t i = 0; i < a.vars.len; i++) {
            const CljFileVar *v = &a.vars.items[i];
            if (v->in_comment || is(v->kind, "declare")) continue;
            CljProjectVar entry = {.ns = str_from(a.ns_name),
                                   .name = str_from(v->name),
                                   .kind = project_kind(v),
                                   .doc = str_from(v->doc),
                                   .path = str_from(path),
                                   .range = v->range,
                                   .is_private = v->is_private};
            for (size_t j = 0; j < v->arglists.len; j++) {
                if (j) str_push(&entry.arglists, '\n');
                str_append(&entry.arglists, v->arglists.items[j]);
            }
            array_push(&p->vars, entry);
        }
    }
    clj_analysis_free(&a);
}
static const CljProjectVar *project_var(const CljProject *p, StrView ns, StrView name) {
    if (p)
        for (size_t i = 0; i < p->vars.len; i++) {
            const CljProjectVar *v = &p->vars.items[i];
            if (sv_eq(str_view(&v->ns), ns) && sv_eq(str_view(&v->name), name)) return v;
        }
    return NULL;
}

static const char *kind_word(const char *k) {
    if (is(k, "defmacro") || is(k, "macro")) return "macro";
    if (is(k, "defn") || is(k, "defn-") || is(k, "function") || is(k, "definline")) return "function";
    if (is(k, "special")) return "special form";
    if (is(k, "defmulti")) return "multimethod";
    if (is(k, "defprotocol")) return "protocol";
    if (is(k, "protocol-method")) return "protocol method";
    if (is(k, "defrecord")) return "record";
    if (is(k, "deftype")) return "type";
    if (is(k, "constructor")) return "constructor";
    if (is(k, "deftest")) return "test";
    return "var";
}
static Str qualified(StrView ns, StrView name) {
    Str s = str_from(ns);
    str_push(&s, '/');
    str_append(&s, name);
    return s;
}
static CljViews split_args(StrView text) {
    CljViews args = ARRAY_INIT;
    for (size_t i = 0; i < text.len;) {
        size_t nl = sv_find_char(text, '\n', i);
        array_push(&args, sv_sub(text, i, nl - i));
        if (nl == SV_NPOS) break;
        i = nl + 1;
    }
    return args;
}
static void append_call(Str *out, StrView name, StrView inner) {
    str_push(out, '(');
    str_append(out, name);
    if (inner.len) {
        str_push(out, ' ');
        str_append(out, inner);
    }
    str_push(out, ')');
}
static Str usage(StrView name, CljViews args) {
    Str out = STR_INIT;
    for (size_t i = 0; i < args.len; i++) {
        StrView inner = args.items[i];
        if (inner.len >= 2 && inner.ptr[0] == '[' && inner.ptr[inner.len - 1] == ']')
            inner = sv_sub(inner, 1, inner.len - 2);
        if (i) str_push(&out, '\n');
        append_call(&out, name, inner);
    }
    return out;
}

CljLspSymbols clj_lsp_symbols(const StrView *lines, size_t count) {
    CljLspSymbols out = ARRAY_INIT;
    CljAnalysis a;
    clj_analyze(&a, lines, count, SV_LIT(""), NULL);
    if (a.ns_form >= 0) {
        CljLspSymbol ns = {.name = str_from(a.ns_name),
                           .kind = CLJ_SYMBOL_NAMESPACE,
                           .parent = -1,
                           .range = clj_at(&a.read, a.ns_form)->range,
                           .sel_range = clj_at(&a.read, a.ns_name_node)->range};
        array_push(&out, ns);
    }
    StrMap parents;
    strmap_init(&parents, sizeof(int));
    for (size_t i = 0; i < a.vars.len; i++) {
        const CljFileVar *v = &a.vars.items[i];
        const char *k = v->kind;
        if (is(k, "constructor") || is(k, "declare")) continue;
        CljLspSymbol s = {.name = str_from(v->name),
                          .range = v->form_range,
                          .sel_range = v->range,
                          .parent = -1,
                          .kind = CLJ_SYMBOL_VARIABLE};
        s.detail = is(k, "defmacro") ? str_from_cstr("macro")
                   : v->arglists.len ? str_from(v->arglists.items[0])
                                     : str_from_cstr(kind_word(k));
        if (is(k, "defn") || is(k, "defn-") || is(k, "defmulti") || is(k, "definline") || is(k, "deftest") ||
            is(k, "defmacro"))
            s.kind = CLJ_SYMBOL_FUNCTION;
        else if (is(k, "defprotocol") || is(k, "definterface"))
            s.kind = CLJ_SYMBOL_INTERFACE;
        else if (is(k, "defrecord"))
            s.kind = CLJ_SYMBOL_STRUCT;
        else if (is(k, "deftype"))
            s.kind = CLJ_SYMBOL_CLASS;
        else if (is(k, "protocol-method")) {
            s.kind = CLJ_SYMBOL_METHOD;
            const int *parent = strmap_get(&parents, v->parent);
            if (parent) s.parent = *parent;
        }
        if (is(k, "defprotocol")) *(int *)strmap_put(&parents, v->name, NULL) = (int)out.len;
        array_push(&out, s);
    }
    strmap_free(&parents);
    clj_analysis_free(&a);
    return out;
}
void clj_lsp_symbols_free(CljLspSymbols *symbols) {
    for (size_t i = 0; i < symbols->len; i++) {
        str_free(&symbols->items[i].name);
        str_free(&symbols->items[i].detail);
    }
    array_free(symbols);
}
static int compare_folds(const void *lhs, const void *rhs, void *ctx) {
    (void)ctx;
    const CljLspFold *a = lhs, *b = rhs;
    return a->start_line == b->start_line ? b->end_line - a->end_line : a->start_line - b->start_line;
}
CljLspFolds clj_lsp_folds(const StrView *lines, size_t count) {
    CljLspFolds out = ARRAY_INIT;
    CljReadResult r = clj_read(lines, count, true);
    for (size_t i = 0; i < r.nodes.len; i++) {
        const CljNode *n = &r.nodes.items[i];
        switch (n->kind) {
            case CLJ_NODE_LIST:
            case CLJ_NODE_VECTOR:
            case CLJ_NODE_MAP:
            case CLJ_NODE_SET:
            case CLJ_NODE_FN:
            case CLJ_NODE_READ_COND:
            case CLJ_NODE_READ_COND_SPLICING:
            case CLJ_NODE_NS_MAP:
            case CLJ_NODE_STRING:
                if (n->range.end_line > n->range.line)
                    array_push(&out, ((CljLspFold){n->range.line, n->range.end_line, ""}));
                break;
            default: break;
        }
    }
    for (size_t i = 0; i < r.comments.len;) {
        int first = r.comments.items[i++].range.line, last = first;
        while (i < r.comments.len && r.comments.items[i].range.line == last + 1) {
            last++;
            i++;
        }
        if (last > first) array_push(&out, ((CljLspFold){first, last, "comment"}));
    }
    clj_read_result_free(&r);
    sort_stable(out.items, out.len, sizeof *out.items, compare_folds, NULL);
    return out;
}

static const CljOccurrence *occurrence(const CljAnalysis *a, int line, int col) {
    int i = clj_occurrence_at(a, line, col);
    return i < 0 ? NULL : &a->occs.items[i];
}
static bool same_target(const CljAnalysis *a, const CljOccurrence *x, const CljOccurrence *y) {
    if (!x || x->target != y->target) return false;
    switch (x->target) {
        case CLJ_TARGET_LOCAL: return x->binding == y->binding;
        case CLJ_TARGET_FILE_VAR: return sv_eq(a->vars.items[x->var].name, a->vars.items[y->var].name);
        case CLJ_TARGET_CORE_VAR:
        case CLJ_TARGET_PROJECT_VAR:
        case CLJ_TARGET_OTHER_VAR: return sv_eq(x->ns, y->ns) && sv_eq(x->name, y->name);
        default: return false;
    }
}
CljLspLocation clj_lsp_definition(const StrView *lines, size_t count, int line, int col, StrView path,
                                  const CljProject *project) {
    CljAnalysis a;
    clj_analyze(&a, lines, count, path, project);
    const CljOccurrence *o = occurrence(&a, line, col);
    CljLspLocation loc = {0};
    if (o && o->target == CLJ_TARGET_LOCAL) {
        loc.found = true;
        loc.range = a.bindings.items[o->binding].range;
    } else if (o && o->target == CLJ_TARGET_FILE_VAR) {
        int first = clj_first_var_named(&a, a.vars.items[o->var].name);
        int pick = first < 0 ? o->var : first;
        for (int i = first; i >= 0; i = a.vars.items[i].next_same)
            if (!a.vars.items[i].declared_only) {
                pick = i;
                break;
            }
        loc.found = true;
        loc.range = a.vars.items[pick].range;
    } else if (o && o->target == CLJ_TARGET_PROJECT_VAR) {
        const CljProjectVar *v = project_var(project, o->ns, o->name);
        if (v) {
            loc.found = true;
            loc.path = str_from(str_view(&v->path));
            loc.range = v->range;
        }
    }
    clj_analysis_free(&a);
    return loc;
}
CljLspReferences clj_lsp_references(const StrView *lines, size_t count, int line, int col, StrView path) {
    CljLspReferences out = ARRAY_INIT;
    CljAnalysis a;
    clj_analyze(&a, lines, count, path, NULL);
    const CljOccurrence *o = occurrence(&a, line, col);
    for (size_t i = 0; i < a.occs.len; i++) {
        const CljOccurrence *x = &a.occs.items[i];
        if (same_target(&a, o, x)) array_push(&out, ((CljLspReference){x->range, x->is_definition}));
    }
    clj_analysis_free(&a);
    return out;
}
static bool renamable(const CljOccurrence *o) {
    return o && (o->target == CLJ_TARGET_LOCAL || o->target == CLJ_TARGET_FILE_VAR);
}
CljLspRenameTarget clj_lsp_prepare_rename(const StrView *lines, size_t count, int line, int col, StrView path) {
    CljLspRenameTarget t = {0};
    CljAnalysis a;
    clj_analyze(&a, lines, count, path, NULL);
    const CljOccurrence *o = occurrence(&a, line, col);
    if (renamable(o)) {
        t.found = true;
        t.range = o->range;
        t.placeholder = str_from(o->target == CLJ_TARGET_LOCAL ? a.bindings.items[o->binding].name : o->text);
    }
    clj_analysis_free(&a);
    return t;
}
static bool valid_name(StrView name) {
    if (!name.len || sv_find_char(name, '/', 0) != SV_NPOS) return false;
    CljReadResult r = clj_read(&name, 1, true);
    bool ok = r.top.len == 1 && !r.errors.len && clj_at(&r, r.top.items[0])->kind == CLJ_NODE_SYMBOL;
    clj_read_result_free(&r);
    return ok;
}
CljLspTextEdits clj_lsp_rename(const StrView *lines, size_t count, int line, int col, StrView new_name, Str *error,
                               StrView path) {
    CljLspTextEdits edits = ARRAY_INIT;
    CljAnalysis a;
    clj_analyze(&a, lines, count, path, NULL);
    const CljOccurrence *o = occurrence(&a, line, col);
    if (!o) {
        if (error) str_set(error, SV_LIT("nothing to rename here"));
    } else if (!renamable(o) || !valid_name(new_name)) {
        if (error) {
            str_set(error, SV_LIT("`"));
            str_append(error, renamable(o) ? new_name : o->text);
            str_append_cstr(error, renamable(o)
                                       ? "` is not a valid symbol name"
                                       : "` is not this file's: only locals and the file's own vars can be renamed");
        }
    } else
        for (size_t i = 0; i < a.occs.len; i++) {
            const CljOccurrence *x = &a.occs.items[i];
            if (!same_target(&a, o, x)) continue;
            CljRange range = x->range;
            // Keep the namespace on qualified references and destructured :keys.
            StrView full = str_view(&clj_at(&a.read, x->node)->text);
            StrView text = o->target == CLJ_TARGET_FILE_VAR ? x->text : full;
            if (o->target == CLJ_TARGET_FILE_VAR ? !sv_eq_cstr(text, "/") : !sv_eq(text, x->text)) {
                size_t slash = sv_find_char(text, '/', 0);
                if (slash != SV_NPOS) range.col += (int)slash + 1;
            }
            array_push(&edits, ((CljLspTextEdit){range, str_from(new_name)}));
        }
    clj_analysis_free(&a);
    return edits;
}
void clj_lsp_text_edits_free(CljLspTextEdits *edits) {
    for (size_t i = 0; i < edits->len; i++)
        str_free(&edits->items[i].new_text);
    array_free(edits);
}

// Completion prefers the first match, from innermost binding to core.
typedef struct {
    CljLspCompletions items;
    StrMap seen;
    StrView prefix;
    int start, end;
} Completion;

static CljLspCompletionItem *offer(Completion *c, StrView label, CljLspKind kind, const char *rank) {
    if (!sv_starts_with(label, c->prefix)) return NULL;
    bool added;
    strmap_put(&c->seen, label, &added);
    if (!added) return NULL;
    CljLspCompletionItem item = {.label = str_from(label),
                                 .insert_text = str_from(label),
                                 .kind = kind,
                                 .replace_start = c->start,
                                 .replace_end = c->end,
                                 .sort_text = str_from_cstr(rank)};
    str_append(&item.sort_text, label);
    array_push(&c->items, item);
    return &c->items.items[c->items.len - 1];
}
static void offer_var(Completion *c, StrView qual, StrView name, CljLspKind kind, StrView args, StrView doc) {
    Str label = qualified(qual, name);
    CljLspCompletionItem *item = offer(c, str_view(&label), kind, "1");
    if (item) {
        CljViews parts = split_args(args);
        item->detail = usage(name, parts);
        item->documentation = str_from(doc);
        array_free(&parts);
    }
    str_free(&label);
}
static void complete_qualified(Completion *c, const CljAnalysis *a, StrView qual) {
    const StrView *alias = clj_map_view(&a->aliases, qual);
    StrView ns = alias ? *alias : qual;
    size_t n;
    const CljCoreName *const *vars = clj_lsp_namespace_vars(ns, &n);
    for (size_t i = 0; i < n; i++) {
        const CljCoreName *v = vars[i];
        offer_var(c, qual, sv_from_cstr(v->name), is(v->kind, "macro") ? CLJ_KIND_KEYWORD : CLJ_KIND_FUNCTION,
                  sv_from_cstr(v->arglists), sv_from_cstr(v->doc));
    }
    if (a->project)
        for (size_t i = 0; i < a->project->vars.len; i++) {
            const CljProjectVar *v = &a->project->vars.items[i];
            if (!v->is_private && sv_eq(str_view(&v->ns), ns))
                offer_var(c, qual, str_view(&v->name), is(v->kind, "var") ? CLJ_KIND_VARIABLE : CLJ_KIND_FUNCTION,
                          str_view(&v->arglists), str_view(&v->doc));
        }
    if (sv_eq(ns, a->ns_name))
        for (size_t i = 0; i < a->vars.len; i++) {
            const CljFileVar *v = &a->vars.items[i];
            offer_var(c, qual, v->name, CLJ_KIND_FUNCTION, SV_LIT(""), v->doc);
        }
}
static bool complete_namespaces(Completion *c, const CljAnalysis *a, int line, int col) {
    int list = clj_list_at(a, line, col);
    if (list < 0 || a->ns_form < 0 || !clj_range_contains(clj_at(&a->read, a->ns_form)->range, line, col)) return false;
    const CljNode *form = clj_at(&a->read, list);
    if (!form->kids.len) return false;
    const CljNode *head = clj_at(&a->read, form->kids.items[0]);
    if (head->kind != CLJ_NODE_KEYWORD ||
        (!sv_eq_cstr(str_view(&head->name), "require") && !sv_eq_cstr(str_view(&head->name), "use")))
        return false;
    StrMap names;
    strmap_init(&names, 1);
    size_t n;
    const CljCoreName *core = CljCoreNames(&n);
    for (size_t i = 0; i < n; i++)
        if (*core[i].ns) strmap_put(&names, sv_from_cstr(core[i].ns), NULL);
    if (a->project)
        for (size_t i = 0; i < strmap_len(&a->project->ns_paths); i++)
            strmap_put(&names, strmap_key_at(&a->project->ns_paths, i), NULL);
    size_t *order = clj_sorted(&names);
    for (size_t i = 0; i < strmap_len(&names); i++) {
        CljLspCompletionItem *it = offer(c, strmap_key_at(&names, order[i]), CLJ_KIND_MODULE, "1");
        if (it) it->detail = str_from_cstr("namespace");
    }
    free(order);
    strmap_free(&names);
    return true;
}
static void complete_unqualified(Completion *c, const CljAnalysis *a, int line, int col) {
    CljNodeIndices locals = clj_locals_at(a, line, col);
    for (size_t i = 0; i < locals.len; i++) {
        const CljBinding *b = &a->bindings.items[locals.items[i]];
        char rank[8];
        snprintf(rank, sizeof rank, "0%03d", i < 999 ? (int)i : 999);
        CljLspCompletionItem *it = offer(c, b->name, CLJ_KIND_VARIABLE, rank);
        if (it) str_appendf(&it->detail, "local (%s)", b->kind);
    }
    array_free(&locals);
    for (size_t i = 0; i < a->vars.len; i++) {
        const CljFileVar *v = &a->vars.items[i];
        const char *k = v->kind;
        bool fn = is(k, "defn") || is(k, "defn-") || is(k, "defmacro") || is(k, "defmulti") ||
                  is(k, "protocol-method") || is(k, "constructor");
        CljLspCompletionItem *item = offer(c, v->name, fn ? CLJ_KIND_FUNCTION : CLJ_KIND_VARIABLE, "1");
        if (item) {
            item->detail = v->arglists.len ? usage(v->name, v->arglists) : str_from_cstr(kind_word(k));
            item->documentation = str_from(v->doc);
        }
    }
    size_t *order = clj_sorted(&a->refers);
    for (size_t i = 0; i < strmap_len(&a->refers); i++) {
        StrView name = strmap_key_at(&a->refers, order[i]);
        CljLspCompletionItem *it = offer(c, name, CLJ_KIND_FUNCTION, "2");
        if (!it) continue;
        StrView ns = *(const StrView *)strmap_value_at(&a->refers, order[i]);
        const CljCoreName *v = clj_lsp_core_var(ns, name);
        const CljProjectVar *pv = project_var(a->project, ns, name);
        it->detail = str_from(ns);
        if (v)
            it->documentation = str_from_cstr(v->doc);
        else if (pv)
            it->documentation = str_from(str_view(&pv->doc));
    }
    free(order);
    size_t n;
    const CljCoreName *core = CljCoreNames(&n);
    for (size_t i = 0; i < n; i++) {
        const CljCoreName *v = &core[i];
        if ((*v->ns && !is(v->ns, "clojure.core")) || v->is_private) continue;
        StrView name = sv_from_cstr(v->name);
        if (strmap_has(&a->core_excluded, name)) continue;
        bool special = is(v->kind, "special");
        CljLspKind kind = special || is(v->kind, "macro") ? CLJ_KIND_KEYWORD
                          : is(v->kind, "function")       ? CLJ_KIND_FUNCTION
                                                          : CLJ_KIND_VARIABLE;
        CljLspCompletionItem *it = offer(c, name, kind, "3");
        if (!it) continue;
        CljViews args = split_args(sv_from_cstr(v->arglists));
        it->detail = special ? str_from_cstr("special form") : usage(name, args);
        it->documentation = str_from_cstr(v->doc);
        array_free(&args);
    }
    if (c->prefix.len && c->prefix.ptr[0] == '&') {
        CljLspCompletionItem *it = offer(c, SV_LIT("&"), CLJ_KIND_OPERATOR, "4");
        if (it) it->detail = str_from_cstr("rest");
    }
}
CljLspCompletions clj_lsp_completions(const StrView *lines, size_t count, int line, int col, StrView path,
                                      const CljProject *project) {
    Completion c = {0};
    if (line < 0 || (size_t)line >= count || col < 0) return c.items;
    StrView text = lines[line];
    c.start = (size_t)col > text.len ? (int)text.len : col;
    c.end = col;
    while (c.start > 0 && !strchr(" \t,()[]{}\";'@^`~\\", text.ptr[c.start - 1]))
        c.start--;
    c.prefix = sv_sub(text, (size_t)c.start, (size_t)(col - c.start));
    strmap_init(&c.seen, 1);
    CljAnalysis a;
    clj_analyze(&a, lines, count, path, project);
    size_t slash = sv_find_char(c.prefix, '/', 0);
    if (c.prefix.len && c.prefix.ptr[0] == ':') {
        for (size_t i = 0; i < a.keywords.len; i++)
            offer(&c, str_view(&clj_at(&a.read, a.keywords.items[i])->text), CLJ_KIND_KEYWORD, "1");
        for (size_t i = 0; i < a.read.nodes.len; i++) {
            const CljNode *node = &a.read.nodes.items[i];
            if (node->kind == CLJ_NODE_KEYWORD) offer(&c, str_view(&node->text), CLJ_KIND_KEYWORD, "1");
        }
        static const char *const builtin[] = {
            ":keys",    ":as",      ":or",     ":strs", ":syms", ":require", ":refer",   ":import",  ":refer-clojure",
            ":exclude", ":only",    ":rename", ":pre",  ":post", ":doc",     ":private", ":dynamic", ":tag",
            ":else",    ":default", ":clj",    ":cljs", ":let",  ":when",    ":while"};
        for (size_t i = 0; i < sizeof builtin / sizeof *builtin; i++)
            offer(&c, sv_from_cstr(builtin[i]), CLJ_KIND_KEYWORD, "2");
    } else if (slash != SV_NPOS && slash > 0)
        complete_qualified(&c, &a, sv_sub(c.prefix, 0, slash));
    else if (!complete_namespaces(&c, &a, line, col))
        complete_unqualified(&c, &a, line, col);
    clj_analysis_free(&a);
    strmap_free(&c.seen);
    return c.items;
}
void clj_lsp_completions_free(CljLspCompletions *items) {
    for (size_t i = 0; i < items->len; i++) {
        CljLspCompletionItem *it = &items->items[i];
        str_free(&it->label);
        str_free(&it->insert_text);
        str_free(&it->detail);
        str_free(&it->documentation);
        str_free(&it->sort_text);
    }
    array_free(items);
}

// File argument views borrow analysis storage. The other sources store a
// newline-separated string, whose split view array belongs to the caller.
typedef struct {
    CljViews args;
    bool split;
    StrView doc;
    const char *kind;
    const CljCoreName *core;
    bool private_var;
} VarInfo;
static VarInfo info(const CljAnalysis *a, const CljOccurrence *o) {
    VarInfo result = {0};
    if (o->target == CLJ_TARGET_FILE_VAR) {
        const CljFileVar *v = &a->vars.items[o->var];
        result.args = v->arglists;
        result.kind = v->kind;
        result.doc = v->doc;
        result.private_var = v->is_private;
    } else if (o->target == CLJ_TARGET_CORE_VAR) {
        const CljCoreName *v = clj_lsp_core_var(o->ns, o->name);
        if (v) {
            result.core = v;
            result.kind = v->kind;
            result.doc = sv_from_cstr(v->doc);
            result.split = true;
            result.args = split_args(sv_from_cstr(v->arglists));
        }
    } else if (o->target == CLJ_TARGET_PROJECT_VAR) {
        const CljProjectVar *v = project_var(a->project, o->ns, o->name);
        if (v) {
            result.kind = v->kind;
            result.doc = str_view(&v->doc);
            result.split = true;
            result.args = split_args(str_view(&v->arglists));
        }
    }
    return result;
}
static void hover_var(CljLspHoverInfo *h, const CljAnalysis *a, const CljOccurrence *o) {
    VarInfo v = info(a, o);
    if (!v.kind) return;
    bool local = o->target == CLJ_TARGET_FILE_VAR;
    StrView ns = local ? a->ns_name : o->ns, name = local ? a->vars.items[o->var].name : o->name;
    Str *text = &h->text;
    h->found = true;
    str_append_cstr(text, "```clojure\n");
    if (v.core && is(v.kind, "special"))
        str_append_cstr(text, *v.core->arglists ? v.core->arglists : v.core->name);
    else {
        Str call = v.args.len ? usage(name, v.args) : qualified(ns, name);
        str_append(text, str_view(&call));
        str_free(&call);
    }
    str_appendf(text, "\n```\n%s%s", kind_word(v.kind), v.private_var ? ", private" : "");
    if (ns.len || !v.core) {
        str_append_cstr(text, " in `");
        str_append(text, ns);
        str_push(text, '`');
    }
    if (v.core && *v.core->added) str_appendf(text, ", since %s", v.core->added);
    if (v.core && *v.core->deprecated) str_appendf(text, " -- **deprecated since %s**", v.core->deprecated);
    if (v.doc.len) {
        str_append_cstr(text, "\n\n");
        str_append(text, v.doc);
    }
    if (v.split) array_free(&v.args);
}
CljLspHoverInfo clj_lsp_hover(const StrView *lines, size_t count, int line, int col, StrView path,
                              const CljProject *project) {
    CljLspHoverInfo h = {0};
    CljAnalysis a;
    clj_analyze(&a, lines, count, path, project);
    const CljOccurrence *o = occurrence(&a, line, col);
    if (!o) {
        for (size_t i = 0; i < a.keywords.len; i++) {
            const CljNode *n = clj_at(&a.read, a.keywords.items[i]);
            if (!clj_range_touches(n->range, line, col)) continue;
            StrView ns = str_view(&n->ns);
            if (n->auto_resolve) {
                const StrView *alias = clj_map_view(&a.aliases, ns);
                ns = !ns.len ? a.ns_name : alias ? *alias : ns;
            }
            h.found = true;
            h.range = n->range;
            str_append_cstr(&h.text, "keyword `:");
            if (ns.len) {
                str_append(&h.text, ns);
                str_push(&h.text, '/');
            }
            str_append(&h.text, str_view(&n->name));
            str_push(&h.text, '`');
            break;
        }
    } else {
        h.range = o->range;
        if (o->target == CLJ_TARGET_LOCAL) {
            const CljBinding *b = &a.bindings.items[o->binding];
            h.found = true;
            str_append_cstr(&h.text, "```clojure\n");
            str_append(&h.text, b->name);
            str_appendf(&h.text, "\n```\nlocal (%s), bound at line %d", b->kind, b->range.line + 1);
        } else if (o->target == CLJ_TARGET_CLASS) {
            h.found = true;
            str_append_cstr(&h.text,
                            o->text.len && o->text.ptr[0] == '.' ? "Java method or field `" : "Java class or member `");
            str_append(&h.text, o->text);
            str_push(&h.text, '`');
        } else if (o->target == CLJ_TARGET_OTHER_VAR) {
            h.found = true;
            str_append_cstr(&h.text, "var `");
            str_append(&h.text, o->ns);
            str_push(&h.text, '/');
            str_append(&h.text, o->name);
            str_append_cstr(&h.text, "` (namespace not indexed)");
        } else
            hover_var(&h, &a, o);
    }
    clj_analysis_free(&a);
    return h;
}

static bool signature(CljLspSignature *sig, StrView name, StrView inner, int arg) {
    if (inner.len >= 2 && inner.ptr[0] == '[') inner = sv_sub(inner, 1, inner.len - 2);
    append_call(&sig->label, name, inner);
    size_t start = 0;
    int depth = 0, fixed = 0;
    bool variadic = false;
    for (size_t i = 0; i <= inner.len; i++) {
        char ch = i == inner.len ? 0 : inner.ptr[i];
        if (i == inner.len || (!depth && (ch == ' ' || ch == ','))) {
            StrView token = sv_sub(inner, start, i - start);
            if (sv_eq_cstr(token, "&"))
                variadic = true;
            else if (token.len) {
                strlist_push(&sig->params, token);
                if (!variadic) fixed++;
            }
            start = i + 1;
        } else if (ch == '[' || ch == '{' || ch == '(')
            depth++;
        else if (ch == ']' || ch == '}' || ch == ')')
            depth--;
    }
    return arg < fixed || variadic;
}
CljLspSignatureHelp clj_lsp_signatures(const StrView *lines, size_t count, int line, int col, StrView path,
                                       const CljProject *project) {
    CljLspSignatureHelp help = {0};
    CljAnalysis a;
    clj_analyze(&a, lines, count, path, project);
    const CljNode *form = clj_at(&a.read, clj_list_at(&a, line, col));
    if (!form->kids.len) goto end;
    int head = form->kids.items[0];
    const CljNode *symbol = clj_at(&a.read, head);
    if (symbol->kind != CLJ_NODE_SYMBOL) goto end;
    const CljOccurrence *o = NULL;
    for (size_t i = 0; i < a.occs.len; i++)
        if (a.occs.items[i].node == head) o = &a.occs.items[i];
    if (!o) goto end;
    VarInfo v = info(&a, o);
    if (v.args.len && !(v.core && is(v.kind, "special"))) {
        int arg = 0;
        for (size_t i = 1; i < form->kids.len; i++) {
            CljRange r = clj_at(&a.read, form->kids.items[i])->range;
            if (r.end_line < line || (r.end_line == line && r.end_col < col))
                arg++;
            else
                break;
        }
        help.found = true;
        help.documentation = str_from(v.doc);
        int best = -1;
        for (size_t i = 0; i < v.args.len; i++) {
            CljLspSignature sig = {0};
            if (signature(&sig, str_view(&symbol->text), v.args.items[i], arg) && best < 0) best = (int)i;
            array_push(&help.signatures, sig);
        }
        help.active_signature = best < 0 ? (int)v.args.len - 1 : best;
        int params = (int)help.signatures.items[help.active_signature].params.len;
        help.active_param = params && arg >= params ? params - 1 : arg;
    }
    if (v.split) array_free(&v.args);
end:
    clj_analysis_free(&a);
    return help;
}
void clj_lsp_signature_help_free(CljLspSignatureHelp *help) {
    for (size_t i = 0; i < help->signatures.len; i++) {
        str_free(&help->signatures.items[i].label);
        strlist_free(&help->signatures.items[i].params);
    }
    array_free(&help->signatures);
    str_free(&help->documentation);
}
