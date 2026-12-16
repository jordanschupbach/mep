#include "clojure_lsp_analysis.h"
#include "base/sort.h"
#include <string.h>

#define VIEW(v) (int)(v).len, ((v).ptr ? (v).ptr : "")

static void report(CljLspDiagnostics *out, CljRange range, CljLspSeverity severity, const char *code, const char *fmt,
                   ...) MEP_PRINTF(5, 6);
static void report(CljLspDiagnostics *out, CljRange range, CljLspSeverity severity, const char *code, const char *fmt,
                   ...) {
    CljLspDiagnostic d = {.range = range, .severity = severity, .code = code};
    va_list ap;
    va_start(ap, fmt);
    str_vappendf(&d.message, fmt, ap);
    va_end(ap);
    array_push(out, d);
}
static bool conditional(CljNodeKind k) {
    return k == CLJ_NODE_READ_COND || k == CLJ_NODE_READ_COND_SPLICING;
}
static bool in_conditional(const CljAnalysis *a, int node) {
    for (int p = clj_at(&a->read, node)->parent; p >= 0; p = clj_at(&a->read, p)->parent)
        if (conditional(clj_at(&a->read, p)->kind)) return true;
    return false;
}
static bool inside(CljRange outer, CljRange inner) {
    return !clj_before(inner, outer) && !clj_before((CljRange){outer.end_line, outer.end_col, 0, 0},
                                                    (CljRange){inner.end_line, inner.end_col, 0, 0});
}
// "[x y & more]" -> 2 fixed, variadic. Destructuring forms count as one.
static bool parse_arglist(StrView s, CljArity *out) {
    if (s.len < 2 || s.ptr[0] != '[' || s.ptr[s.len - 1] != ']') return false;
    int depth = 0;
    bool in_token = false, amp = false;
    CljArity a = {0};
    for (size_t k = 1; k + 1 < s.len; k++) {
        const char c = s.ptr[k];
        if (c == '[' || c == '{' || c == '(') {
            if (depth == 0) {
                if (amp)
                    a.variadic = true;
                else
                    a.fixed++;
                amp = false;
            }
            depth++;
            in_token = false;
            continue;
        }
        if (c == ']' || c == '}' || c == ')') {
            depth--;
            continue;
        }
        if (depth > 0) continue;
        if (c == ' ' || c == ',') {
            in_token = false;
            continue;
        }
        if (in_token) continue;
        in_token = true;
        if (c == '&' && (k + 2 >= s.len || s.ptr[k + 1] == ' ')) {
            amp = true;
            continue;
        }
        if (c == '^') { // a type hint: the next token is the parameter
            in_token = false;
            while (k + 1 < s.len && s.ptr[k + 1] != ' ')
                k++;
            continue;
        }
        // A documentation arglist's `xform*` stands for any number of them.
        size_t e = k;
        while (e + 1 < s.len && s.ptr[e + 1] != ' ' && s.ptr[e + 1] != ']')
            e++;
        if (s.ptr[e] == '*') {
            a.variadic = true;
            continue;
        }
        if (amp) {
            a.variadic = true;
            amp = false;
        } else {
            a.fixed++;
        }
    }
    *out = a;
    return true;
}
static void check_namespace(const CljAnalysis *a, CljLspDiagnostics *out) {
    if (sv_eq_cstr(a->ext, "clj")) {
        for (size_t i = 0; i < a->read.nodes.len; i++) {
            const CljNode *n = &a->read.nodes.items[i];
            if (!conditional(n->kind)) continue;
            report(out, n->range, CLJ_LSP_ERROR, "reader-conditional",
                   "Conditional read not allowed (reader conditionals belong in .cljc files)");
            break;
        }
    }
    if (a->ns_name_node < 0 || !a->path.len ||
        !(sv_eq_cstr(a->ext, "clj") || sv_eq_cstr(a->ext, "cljc") || sv_eq_cstr(a->ext, "cljs")))
        return;
    Str tail = str_printf("/%.*s.%.*s", VIEW(a->ns_name), VIEW(a->ext));
    for (size_t i = 1; i <= a->ns_name.len; i++) {
        if (tail.ptr[i] == '.')
            tail.ptr[i] = '/';
        else if (tail.ptr[i] == '-')
            tail.ptr[i] = '_';
    }
    if (!sv_ends_with(a->path, str_view(&tail)) && !sv_eq_cstr(a->path, tail.ptr + 1))
        report(out, clj_at(&a->read, a->ns_name_node)->range, CLJ_LSP_WARNING, "namespace-name-mismatch",
               "Namespace %.*s does not match the file's path: it would be %s", VIEW(a->ns_name), tail.ptr + 1);
    str_free(&tail);
}

static void check_names(const CljAnalysis *a, CljLspDiagnostics *out) {
    if (!a->clj_checks) return;
    StrMap names;
    strmap_init(&names, 1);
    ARRAY(const CljOccurrence *) unresolved = {0};
    // Too many unresolved names suggest a context the analyzer cannot see.
    for (size_t i = 0; i < a->occs.len && strmap_len(&names) <= 5; i++) {
        const CljOccurrence *o = &a->occs.items[i];
        if (!o->checked || o->is_definition || o->target != CLJ_TARGET_UNRESOLVED) continue;
        if (o->alias_unknown) {
            if (sv_find_char(o->ns, '.', 0) != SV_NPOS) continue;
            Str key = str_from(o->ns);
            str_push(&key, '/');
            strmap_put(&names, str_view(&key), NULL);
            str_free(&key);
        } else
            strmap_put(&names, o->text, NULL);
        array_push(&unresolved, o);
    }
    if (strmap_len(&names) <= 5)
        for (size_t i = 0; i < unresolved.len; i++) {
            const CljOccurrence *o = unresolved.items[i];
            if (o->alias_unknown)
                report(out, o->range, CLJ_LSP_ERROR, "unresolved-namespace", "No such namespace: %.*s", VIEW(o->ns));
            else if (o->ns.len && sv_find_char(o->text, '/', 0) != SV_NPOS)
                report(out, o->range, CLJ_LSP_ERROR, "unresolved-var", "No such var: %.*s", VIEW(o->text));
            else
                report(out, o->range, CLJ_LSP_ERROR, "unresolved-symbol",
                       "Unable to resolve symbol: %.*s in this context", VIEW(o->text));
        }
    array_free(&unresolved);
    strmap_free(&names);
    for (size_t i = 0; i < a->occs.len; i++) {
        const CljOccurrence *o = &a->occs.items[i];
        if (o->checked && o->not_public)
            report(out, o->range, CLJ_LSP_WARNING, "private-var", "var: #'%.*s/%.*s is not public", VIEW(o->ns),
                   VIEW(o->name));
    }
    for (size_t i = 0; i < a->occs.len; i++) {
        const CljOccurrence *o = &a->occs.items[i];
        if (!o->checked || o->is_definition || o->target != CLJ_TARGET_FILE_VAR) continue;
        const CljFileVar *d = NULL;
        for (int k = clj_first_var_named(a, a->vars.items[o->var].name); k >= 0; k = a->vars.items[k].next_same) {
            const CljFileVar *v = &a->vars.items[k];
            if (v->in_comment || v->other_platform) continue;
            if (!d || v->top < d->top || (v->top == d->top && clj_before(v->form_range, d->form_range))) d = v;
        }
        if (!d || !strcmp(d->kind, "def-macro")) continue;
        if (d->top > o->top ||
            (d->top == o->top && clj_before(o->range, d->form_range) && !inside(d->form_range, o->range)))
            report(out, o->range, CLJ_LSP_ERROR, "use-before-definition",
                   "Unable to resolve symbol: %.*s in this context (it is defined below, at line %d: move it up, or "
                   "`declare` it)",
                   VIEW(o->text), d->range.line + 1);
    }
}

typedef ARRAY(CljArity) Arities;
static bool parse_arities(Arities *arities, StrView args) {
    StrView field;
    while (args.len && sv_split_next(&args, '\n', &field)) {
        CljArity ar;
        if (!parse_arglist(field, &ar)) return false;
        array_push(arities, ar);
    }
    return true;
}
static bool function_def(const char *kind) {
    return !strcmp(kind, "defn") || !strcmp(kind, "defn-") || !strcmp(kind, "defmacro");
}
static void check_call(const CljAnalysis *a, const CljCall *c, CljLspDiagnostics *out) {
    if (!c->checked || a->own_vocab_ns) return;
    const CljOccurrence *h = &a->occs.items[c->head];
    const CljNode *n = clj_at(&a->read, c->node);
    for (size_t i = 0; i < n->kids.len; i++)
        if (clj_at(&a->read, n->kids.items[i])->kind == CLJ_NODE_READ_COND_SPLICING) return;
    Arities ars = {0};
    Str who = {0};
    if (h->target == CLJ_TARGET_CORE_VAR) {
        const CljCoreName *v = clj_lsp_core_var(h->ns, h->name);
        if (!v || strcmp(v->kind, "function") || !parse_arities(&ars, sv_from_cstr(v->arglists))) goto done;
        if (h->ns.len) {
            str_append(&who, h->ns);
            str_push(&who, '/');
        }
        str_append(&who, h->name);
    } else if (h->target == CLJ_TARGET_FILE_VAR) {
        const CljFileVar *v = &a->vars.items[h->var];
        if (!function_def(v->kind) && strcmp(v->kind, "constructor") && strcmp(v->kind, "def")) return;
        if (clj_count_vars_named(a, v->name) != 1) return;
        for (size_t i = 0; i < v->arities.len; i++)
            array_push(&ars, v->arities.items[i]);
    } else if (h->target == CLJ_TARGET_PROJECT_VAR && a->project) {
        for (size_t i = 0; i < a->project->vars.len; i++) {
            const CljProjectVar *v = &a->project->vars.items[i];
            if (!sv_eq(str_view(&v->ns), h->ns) || !sv_eq(str_view(&v->name), h->name) || !strcmp(v->kind, "var"))
                continue;
            if (!parse_arities(&ars, str_view(&v->arglists))) goto done;
        }
    }
    if (!ars.len) goto done;
    for (size_t i = 0; i < ars.len; i++) {
        CljArity ar = ars.items[i];
        if (c->argc == ar.fixed || (ar.variadic && c->argc >= ar.fixed)) goto done;
    }
    if (!who.len) str_append(&who, h->text);
    str_appendf(&who, " is called with %d arg%s but expects ", c->argc, c->argc == 1 ? "" : "s");
    for (size_t i = 0; i < ars.len; i++) {
        if (i) str_append_cstr(&who, i + 1 == ars.len ? " or " : ", ");
        str_appendf(&who, "%d%s", ars.items[i].fixed, ars.items[i].variadic ? "+" : "");
    }
    report(out, h->range, CLJ_LSP_ERROR, "invalid-arity", "%s", str_cstr(&who));
done:
    str_free(&who);
    array_free(&ars);
}

// Count symbols even in branches spliced out for another platform, and
// names deliberately captured by a syntax-quoted macro template.
static void check_unused(const CljAnalysis *a, CljLspDiagnostics *out) {
    StrMap by_name;
    strmap_init(&by_name, 1);
    CljNodeIndices stack = {0}, elsewhere = {0};
    for (size_t i = 0; i < a->read.nodes.len; i++) {
        const CljNode *n = &a->read.nodes.items[i];
        if (conditional(n->kind)) {
            for (size_t j = 1; j < n->kids.len; j += 2)
                array_push(&stack, n->kids.items[j]);
        } else if (n->kind == CLJ_NODE_UNQUOTE && n->kids.len) {
            const CljNode *q = clj_at(&a->read, n->kids.items[0]);
            if (q->kind != CLJ_NODE_QUOTE || !q->kids.len) continue;
            const CljNode *s = clj_at(&a->read, q->kids.items[0]);
            if (s->kind == CLJ_NODE_SYMBOL) strmap_put(&by_name, str_view(&s->text), NULL);
        }
    }
    while (stack.len) {
        int x = array_pop(&stack);
        const CljNode *n = clj_at(&a->read, x);
        if (n->kind == CLJ_NODE_SYMBOL) array_push(&elsewhere, x);
        for (size_t j = 0; j < n->kids.len; j++)
            array_push(&stack, n->kids.items[j]);
    }
    array_free(&stack);
    for (size_t i = 0; i < a->bindings.len; i++) {
        const CljBinding *b = &a->bindings.items[i];
        if (b->uses || b->soft || b->exempt || !b->name.len || sv_eq_cstr(b->name, "&") || sv_eq_cstr(b->name, "this"))
            continue;
        if (!strcmp(b->kind, "fn-name") || !strcmp(b->kind, "field") || !strcmp(b->kind, "macro") ||
            strmap_has(&by_name, b->name))
            continue;
        bool used = false;
        for (size_t j = 0; j < elsewhere.len; j++) {
            const CljNode *n = clj_at(&a->read, elsewhere.items[j]);
            if (sv_eq(str_view(&n->text), b->name) && clj_range_contains(b->scope, n->range.line, n->range.col) &&
                (n->range.line != b->range.line || n->range.col != b->range.col)) {
                used = true;
                break;
            }
        }
        if (!used) report(out, b->range, CLJ_LSP_WARNING, "unused-binding", "unused binding %.*s", VIEW(b->name));
    }
    array_free(&elsewhere);
    strmap_free(&by_name);
    if (a->has_in_ns || a->own_vocab_ns || a->ns_form < 0) return;
    for (size_t i = 0; i < a->vars.len; i++) {
        const CljFileVar *v = &a->vars.items[i];
        if (!v->is_private || v->uses || v->in_comment || !strcmp(v->kind, "declare")) continue;
        bool used = false;
        for (size_t j = 0; j < a->occs.len; j++) {
            const CljOccurrence *o = &a->occs.items[j];
            if (!o->is_definition && o->target == CLJ_TARGET_FILE_VAR && sv_eq(a->vars.items[o->var].name, v->name)) {
                used = true;
                break;
            }
        }
        if (!used)
            report(out, v->range, CLJ_LSP_WARNING, "unused-private-var", "Unused private var %.*s/%.*s",
                   VIEW(a->ns_name), VIEW(v->name));
    }
}

static void check_requires(CljAnalysis *a, CljLspDiagnostics *out) {
    if (!a->reqs.len) return;
    StrMap aliases, names, required;
    strmap_init(&aliases, 1);
    strmap_init(&names, 1);
    strmap_init(&required, sizeof(int));
    // A symbol in the ns declaration does not count as a use.
    bool *declaration = arena_calloc(&a->arena, a->read.nodes.len, sizeof(bool));
    CljNodeIndices stack = {0};
    if (a->ns_form >= 0) array_push(&stack, a->ns_form);
    while (stack.len) {
        int k = array_pop(&stack);
        declaration[k] = true;
        const CljNode *n = clj_at(&a->read, k);
        for (size_t j = 0; j < n->kids.len; j++)
            array_push(&stack, n->kids.items[j]);
        for (size_t j = 0; j < n->meta.len; j++)
            array_push(&stack, n->meta.items[j]);
    }
    array_free(&stack);
    for (size_t i = 0; i < a->read.nodes.len; i++) {
        const CljNode *n = &a->read.nodes.items[i];
        if (n->kind == CLJ_NODE_SYMBOL && !declaration[i])
            strmap_put(&names, str_view(&n->text), NULL);
        else if (n->kind != CLJ_NODE_KEYWORD || !n->auto_resolve)
            continue;
        if (n->ns.len) strmap_put(&aliases, str_view(&n->ns), NULL);
    }
    for (size_t i = 0; i < a->reqs.len; i++) {
        const CljRequire *r = &a->reqs.items[i];
        if (r->node >= 0 && in_conditional(a, r->node)) continue;
        if (++*(int *)strmap_put(&required, r->ns, NULL) == 2 && r->node >= 0)
            report(out, clj_at(&a->read, r->node)->range, CLJ_LSP_WARNING, "duplicate-require",
                   "Duplicate require of %.*s", VIEW(r->ns));
        if (r->side_effect || r->refer_all || r->is_use) continue;
        bool used = strmap_has(&aliases, r->ns) ||
                    (r->alias.len &&
                     (strmap_has(&aliases, r->alias) || (!sv_eq_cstr(a->ext, "clj") && strmap_has(&names, r->alias))));
        for (size_t j = 0; j < r->refer_nodes.len; j++) {
            const CljNode *ref = clj_at(&a->read, r->refer_nodes.items[j]);
            if (strmap_has(&names, str_view(&ref->text))) used = true;
        }
        if (!used && r->node >= 0) {
            report(out, clj_at(&a->read, r->node)->range, CLJ_LSP_WARNING, "unused-namespace",
                   "namespace %.*s is required but never used", VIEW(r->ns));
            continue;
        }
        for (size_t j = 0; j < r->refer_nodes.len; j++) {
            const CljNode *ref = clj_at(&a->read, r->refer_nodes.items[j]);
            if (!strmap_has(&names, str_view(&ref->text)))
                report(out, ref->range, CLJ_LSP_WARNING, "unused-referred-var", "#'%.*s/%s is referred but never used",
                       VIEW(r->ns), str_cstr(&ref->text));
        }
    }
    strmap_free(&required);
    strmap_free(&aliases);
    strmap_free(&names);
}
static void check_definitions(const CljAnalysis *a, CljLspDiagnostics *out) {
    StrMap seen;
    strmap_init(&seen, sizeof(int));
    for (size_t i = 0; i < a->vars.len; i++) {
        const CljFileVar *v = &a->vars.items[i];
        if (!function_def(v->kind) && strcmp(v->kind, "def")) continue;
        if (v->in_comment || in_conditional(a, v->form)) continue;
        bool added;
        int *line = strmap_put(&seen, v->name, &added);
        if (added)
            *line = v->range.line + 1;
        else
            report(out, v->range, CLJ_LSP_WARNING, "redefined-var",
                   "redefined var #'%.*s/%.*s (first defined at line %d)", VIEW(a->ns_name), VIEW(v->name), *line);
    }
    strmap_free(&seen);
    for (size_t i = 0; i < a->vars.len; i++) {
        const CljFileVar *v = &a->vars.items[i];
        if (!function_def(v->kind)) continue;
        const CljNodeIndices *kids = &clj_at(&a->read, v->form)->kids;
        if (kids->len < 5 || clj_at(&a->read, kids->items[2])->kind != CLJ_NODE_VECTOR) continue;
        const CljNode *doc = clj_at(&a->read, kids->items[3]);
        if (doc->kind == CLJ_NODE_STRING)
            report(out, doc->range, CLJ_LSP_WARNING, "misplaced-docstring",
                   "Misplaced docstring: it goes before the parameter vector");
    }
    for (size_t i = 0; i < a->occs.len; i++) {
        const CljOccurrence *o = &a->occs.items[i];
        if (o->target != CLJ_TARGET_CORE_VAR || o->is_definition || !o->checked) continue;
        const CljCoreName *v = clj_lsp_core_var(o->ns, o->name);
        if (v && *v->deprecated)
            report(out, o->range, CLJ_LSP_WARNING, "deprecated-var", "%.*s/%.*s is deprecated since %s", VIEW(o->ns),
                   VIEW(o->name), v->deprecated);
    }
}
static void check_hints(const CljAnalysis *a, CljLspDiagnostics *out) {
    for (size_t i = 0; i < a->calls.len; i++) {
        const CljCall *c = &a->calls.items[i];
        const CljOccurrence *h = &a->occs.items[c->head];
        if (!c->checked || h->target != CLJ_TARGET_CORE_VAR) continue;
        const CljNode *n = clj_at(&a->read, c->node);
        if (!h->ns.len && sv_eq_cstr(h->name, "do") && c->argc == 1 && n->kind == CLJ_NODE_LIST)
            report(out, h->range, CLJ_LSP_HINT, "redundant-do", "redundant do: it wraps a single form");
        if (sv_eq_cstr(h->name, "not") && sv_eq_cstr(h->ns, "clojure.core") && n->kids.len == 2) {
            const CljNode *arg = clj_at(&a->read, n->kids.items[1]);
            if (arg->kind == CLJ_NODE_LIST && arg->kids.len &&
                clj_is_symbol(clj_at(&a->read, arg->kids.items[0]), "empty?"))
                report(out, n->range, CLJ_LSP_HINT, "not-empty", "(not (empty? x)) is (seq x), the idiom");
        }
    }
}
static int compare_diag(const void *lhs, const void *rhs, void *ctx) {
    (void)ctx;
    const CljLspDiagnostic *x = lhs, *y = rhs;
    return clj_before(x->range, y->range) ? -1 : clj_before(y->range, x->range) ? 1 : 0;
}
CljLspDiagnostics clj_lsp_diagnostics(const StrView *lines, size_t count, StrView path, const CljProject *project) {
    CljLspDiagnostics out = {0};
    CljAnalysis a;
    clj_analyze(&a, lines, count, path, project);
    for (size_t i = 0; i < a.read.errors.len; i++) {
        const CljReadError *e = &a.read.errors.items[i];
        array_push(&out, ((CljLspDiagnostic){e->range, CLJ_LSP_ERROR, e->code, str_from(str_view(&e->message))}));
    }
    if (!sv_eq_cstr(a.ext, "edn")) {
        for (size_t i = 0; i < a.shape.len; i++) {
            const CljShape *d = &a.shape.items[i];
            array_push(&out, ((CljLspDiagnostic){d->range, d->severity, d->code, str_from(d->message)}));
        }
        check_namespace(&a, &out);
        check_names(&a, &out);
        for (size_t i = 0; i < a.calls.len; i++)
            check_call(&a, &a.calls.items[i], &out);
        check_unused(&a, &out);
        check_requires(&a, &out);
        check_definitions(&a, &out);
        check_hints(&a, &out);
        sort_stable(out.items, out.len, sizeof *out.items, compare_diag, NULL);
    }
    clj_analysis_free(&a);
    return out;
}
void clj_lsp_diagnostics_free(CljLspDiagnostics *out) {
    for (size_t i = 0; i < out->len; i++)
        str_free(&out->items[i].message);
    array_free(out);
}
Str clj_lsp_format_diagnostic(StrView path, const CljLspDiagnostic *d) {
    static const char *const names[] = {"", "error", "warning", "info", "hint"};
    Str s = str_from(sv_eq_cstr(path, "-") ? SV_LIT("<stdin>") : path);
    str_appendf(&s, ":%d:%d: %s: ", d->range.line + 1, d->range.col + 1, names[d->severity]);
    str_append(&s, str_view(&d->message));
    str_appendf(&s, " [%s]", d->code);
    return s;
}
bool clj_lsp_diagnostic_fails(const CljLspDiagnostic *d) {
    return d->severity == CLJ_LSP_ERROR || d->severity == CLJ_LSP_WARNING;
}
