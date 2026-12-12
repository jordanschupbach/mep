// mep's JavaScript language server, analysis half: the diagnostics. See
// js_lsp.h; the scope model is js_lsp_internal.h, hover/completion/
// navigation are js_lsp_features.c.
//
// The codes are ESLint's rule names, and the semantics follow ESLint's rule
// documentation (MIT), narrowed where real code showed the rule to be an
// opinion rather than a bug finder -- see help/js-lsp.org's calibration
// section for each narrowing and the corpus numbers behind it.
#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/sort.h"
#include "js_lsp_internal.h"

static uint64_t pk(const void *p) { return (uint64_t)(uintptr_t)p; }
static bool sveq(StrView a, const char *b) { return sv_eq_cstr(a, b); }

static bool is_function(const JsNode *n) {
    return n && (n->type == JSN_FunctionDeclaration || n->type == JSN_FunctionExpression ||
                 n->type == JSN_ArrowFunctionExpression);
}

static bool contains(const JsNode *outer, const JsNode *inner) {
    return outer && inner && outer->start <= inner->start && inner->end <= outer->end;
}

// JavaScript's ToString for a number used as a property key (the common cases).
static void number_key(Str *out, const JsNode *lit) {
    const double v = lit->num;
    if (isfinite(v) && v == floor(v) && fabs(v) < 1e15) {
        char buf[32];
        snprintf(buf, sizeof buf, "%lld", (long long)v);
        str_set(out, sv_from_cstr(buf));
        return;
    }
    str_set(out, lit->str);
}

// The name a non-computed property key stands for, or false for a computed one.
static bool key_name(const JsNode *prop, Str *out) {
    if (jn_has(prop, JS_FLAG_COMPUTED)) return false;
    const JsNode *k = jn_key(prop);
    if (!k) return false;
    if (k->type == JSN_Identifier) {
        str_set(out, k->str);
        return true;
    }
    if (k->type == JSN_PrivateIdentifier) {
        str_set(out, SV_LIT("#"));
        str_append(out, k->str);
        return true;
    }
    if (k->type == JSN_Literal) {
        if (k->lit == JS_LIT_STRING) {
            str_set(out, k->str2);
            return true;
        }
        if (k->lit == JS_LIT_NUMBER) {
            number_key(out, k);
            return true;
        }
        if (k->lit == JS_LIT_BIGINT) {
            str_set(out, k->str2);
            return true;
        }
        if (k->lit == JS_LIT_NULL) {
            str_set(out, SV_LIT("null"));
            return true;
        }
        if (k->lit == JS_LIT_BOOL) {
            str_set(out, jn_has(k, JS_FLAG_BOOL_VALUE) ? SV_LIT("true") : SV_LIT("false"));
            return true;
        }
    }
    return false;
}

static bool is_global_nan(const JsLspDoc *doc, const JsNode *n) {
    if (!n) return false;
    if (n->type == JSN_Identifier && sveq(n->str, "NaN")) {
        const JsRef *r = jslsp_id_ref(doc, n);
        return r && !r->var;
    }
    if (n->type == JSN_MemberExpression && !jn_has(n, JS_FLAG_COMPUTED) && jn_object(n) &&
        jn_object(n)->type == JSN_Identifier && sveq(jn_object(n)->str, "Number") && jn_property(n) &&
        sveq(jn_property(n)->str, "NaN"))
        return true;
    return false;
}

static bool terminates(const JsNode *s) {
    if (!s) return false;
    switch (s->type) {
        case JSN_ReturnStatement:
        case JSN_ThrowStatement:
        case JSN_BreakStatement:
        case JSN_ContinueStatement:
            return true;
        case JSN_BlockStatement: {
            const JsNodeList l = jn_body_list(s);
            for (uint32_t i = 0; i < l.count; i++) {
                if (terminates(l.items[i])) return true;
            }
            return false;
        }
        case JSN_IfStatement:
            return jn_alternate(s) && terminates(jn_consequent(s)) && terminates(jn_alternate(s));
        case JSN_TryStatement: {
            if (jn_finalizer(s) && terminates(jn_finalizer(s))) return true;
            const JsNode *h = jn_handler(s);
            return terminates(jn_block(s)) && (!h || terminates(jn_body(h)));
        }
        default:
            return false;
    }
}

// Statements that are fine after a return: hoisted declarations with no effect where they stand.
static bool inert(const JsNode *s) {
    if (!s) return true;
    if (s->type == JSN_FunctionDeclaration || s->type == JSN_EmptyStatement) return true;
    // TypeScript declarations that emit no code.
    if (s->type == JSN_TSInterfaceDeclaration || s->type == JSN_TSTypeAliasDeclaration ||
        s->type == JSN_TSDeclareFunction || jn_has_ts(s, JS_TS_DECLARE) ||
        (s->type == JSN_TSEnumDeclaration && jn_has_ts(s, JS_TS_CONST)))
        return true;
    if (s->type == JSN_TSModuleDeclaration) return true;  // hoisted like a function, when it is code at all
    if (s->type == JSN_VariableDeclaration && sveq(s->kind, "var")) {
        const JsNodeList ds = jn_declarations(s);
        for (uint32_t i = 0; i < ds.count; i++) {
            if (ds.items[i] && jn_init(ds.items[i])) return false;
        }
        return true;
    }
    return false;
}

static bool has_comment_in(const JsLspDoc *doc, uint32_t a, uint32_t b) {
    for (size_t i = 0; i < doc->parse.comments.len; i++) {
        const JsComment *c = &doc->parse.comments.items[i];
        if (c->start >= a && c->end <= b) return true;
        if (c->start >= b) break;
    }
    return false;
}

// A member chain made of names only: a, a.b, this.a.b.
static bool plain_chain(const JsNode *n) {
    while (n && n->type == JSN_MemberExpression) {
        if (jn_has(n, JS_FLAG_COMPUTED) || jn_has(n, JS_FLAG_OPTIONAL)) return false;
        n = jn_object(n);
    }
    return n && (n->type == JSN_Identifier || n->type == JSN_ThisExpression);
}

static bool is_typeof_value(StrView s) {
    static const char *const kValues[] = {"undefined", "object", "boolean", "number",
                                          "string",    "function", "symbol", "bigint"};
    for (size_t i = 0; i < sizeof kValues / sizeof kValues[0]; i++) {
        if (sveq(s, kValues[i])) return true;
    }
    return false;
}

// Is this function's parameter list its own, or dictated by whoever calls it (a callback, a
// method, a handler stored somewhere)? Own: a declaration or a variable's initializer that the
// file only ever calls.
static bool own_signature(const JsLspDoc *doc, const JsNode *fn) {
    const JsVar *named = NULL;
    if (fn->type == JSN_FunctionDeclaration) {
        if (!jn_id(fn)) return false;
        named = jslsp_decl_var(doc, jn_id(fn));
    } else {
        const JsNode *p = jslsp_parent(doc, fn);
        if (!p || p->type != JSN_VariableDeclarator || jn_init(p) != fn || !jn_id(p) ||
            jn_id(p)->type != JSN_Identifier)
            return false;
        named = jslsp_decl_var(doc, jn_id(p));
    }
    if (!named || named->exported) return false;
    for (size_t i = 0; i < named->refs.len; i++) {
        const JsRef *r = named->refs.items[i];
        const JsNode *p = jslsp_parent(doc, r->id);
        if (!p) return false;
        if ((p->type == JSN_CallExpression || p->type == JSN_NewExpression) && jn_callee(p) == r->id) continue;
        return false;  // passed, stored or exported: an interface
    }
    return true;
}

typedef struct Linter {
    const JsLspDoc *doc;
    JsLspDiagArray out;
    bool broken;
    uint32_t cut;
    IntMap fn_scope;  // function node -> const JsScope *
} Linter;

static bool is_word_byte(char c) {
    const unsigned char u = (unsigned char)c;
    return isalnum(u) || c == '_' || c == '$' || u >= 0x80;
}

static JsLspDiag *add(Linter *l, uint32_t a, uint32_t b, JsLspSev sev, const char *code, StrView msg) {
    JsLspDiag d;
    memset(&d, 0, sizeof d);
    d.range = jslsp_range(l->doc, a, a > b ? a : b);
    d.severity = sev;
    d.code = str_from_cstr(code);
    d.message = str_from(msg);
    array_push(&l->out, d);
    return &array_last(&l->out);
}

static bool rules_have(const StrList *rules, const char *code) {
    if (rules->len == 0) return true;
    for (size_t i = 0; i < rules->len; i++) {
        if (sveq(str_view(&rules->items[i]), code)) return true;
    }
    return false;
}

static bool suppressed(const Linter *l, uint32_t off, const char *code) {
    const JsDirectives *d = &l->doc->directives;
    const JsRuleListArray *lists =
        (const JsRuleListArray *)intmap_get(&d->lines, (uint64_t)(int64_t)jslsp_line_of(l->doc, off));
    if (lists) {
        for (size_t i = 0; i < lists->len; i++) {
            if (rules_have(&lists->items[i], code)) return true;
        }
    }
    for (size_t i = 0; i < d->regions.len; i++) {
        const JsDirRegion *r = &d->regions.items[i];
        if (r->from <= off && off < r->to && rules_have(&r->rules, code)) return true;
    }
    return false;
}

static JsLspDiag *lint(Linter *l, uint32_t a, uint32_t b, JsLspSev sev, const char *code, StrView msg) {
    // On a repaired tree only what lies wholly before the first error can be trusted.
    if (a > l->cut || (l->cut != UINT32_MAX && b > l->cut)) return NULL;
    if (suppressed(l, a, code)) return NULL;
    return add(l, a, b, sev, code, msg);
}

static JsLspDiag *lint_node(Linter *l, const JsNode *n, JsLspSev sev, const char *code, StrView msg) {
    return lint(l, n->start, n->end, sev, code, msg);
}

// lint_node with a message built of "pre" + name + "post"; frees nothing of the caller's.
static JsLspDiag *lint_node3(Linter *l, const JsNode *n, JsLspSev sev, const char *code, const char *pre,
                             StrView mid, const char *post) {
    Str m = str_from_cstr(pre);
    str_append(&m, mid);
    str_append_cstr(&m, post);
    JsLspDiag *d = lint_node(l, n, sev, code, str_view(&m));
    str_free(&m);
    return d;
}

// ---- variables ----

static bool scope_dynamic(const JsScope *s) {
    for (; s; s = s->parent) {
        if (s->dynamic) return true;
    }
    return false;
}

// The declaration a declaring identifier names (for the self-use test of merged declarations).
static const JsNode *decl_of(const Linter *l, const JsNode *id) {
    const JsNode *p = jslsp_parent(l->doc, id);
    if (!p) return NULL;
    switch (p->type) {
        case JSN_TSInterfaceDeclaration:
        case JSN_TSTypeAliasDeclaration:
        case JSN_TSEnumDeclaration:
        case JSN_TSModuleDeclaration:
        case JSN_ClassDeclaration:
        case JSN_TSDeclareFunction:
            return jn_id(p) == id ? p : NULL;
        default:
            return NULL;
    }
}

// A read that counts as a use: not `x++;`, and not from inside the variable's own
// definition (a function calling itself, a class naming itself).
static bool counts_as_use(const Linter *l, const JsVar *v, const JsRef *r) {
    if (!r->read || r->for_itself) return false;
    const JsNode *self = NULL;
    if (v->kind == JSV_FUNCTION || v->kind == JSV_CLASS || v->kind == JSV_INTERFACE || v->kind == JSV_TYPE_ALIAS ||
        v->kind == JSV_ENUM || v->kind == JSV_NAMESPACE)
        self = v->decl;
    // A merged declaration (overloads, `interface A` + `namespace A`): a use inside any of them
    // is the name's own.
    if (v->ids.len > 1 && l->doc->typescript) {
        for (size_t i = 0; i < v->ids.len; i++) {
            const JsNode *d = decl_of(l, v->ids.items[i]);
            if (d && d != v->decl && contains(d, r->id) && !is_function(d)) return false;
        }
    }
    if (v->init && (is_function(v->init) || v->init->type == JSN_ClassExpression)) self = v->init;
    if (self && contains(self, r->id)) return false;
    return true;
}

static bool used(const Linter *l, const JsVar *v, bool loop_only) {
    if (!loop_only) {
        for (size_t i = 0; i < v->refs.len; i++) {
            if (counts_as_use(l, v, v->refs.items[i])) return true;
        }
    }
    // `for (const k in o) return true;` tests for a key: ESLint counts that as a use.
    const JsNode *d = v->decl;
    const JsNode *decl = d && d->type == JSN_VariableDeclarator ? jslsp_parent(l->doc, d) : NULL;
    const JsNode *loop = decl ? jslsp_parent(l->doc, decl) : NULL;
    if (loop && (loop->type == JSN_ForInStatement || loop->type == JSN_ForOfStatement) && jn_left(loop) == decl) {
        const JsNode *b = jn_body(loop);
        if (b && b->type == JSN_BlockStatement) b = jn_body_list(b).count == 0 ? NULL : jn_body_list(b).items[0];
        if (b && b->type == JSN_ReturnStatement) return true;
    }
    return false;
}

// Used, and how: 0 unused, 1 used, 2 only in types (`typeof x`) -- a value only used as a type.
static int usage(const Linter *l, const JsVar *v) {
    bool in_type = false;
    for (size_t i = 0; i < v->refs.len; i++) {
        const JsRef *r = v->refs.items[i];
        if (!counts_as_use(l, v, r)) continue;
        if (!r->in_type || (v->ns & JS_NS_TYPE)) return 1;
        in_type = true;
    }
    if (in_type) return used(l, v, true) ? 1 : 2;
    return used(l, v, true) ? 1 : 0;
}

static void pragma_names(const Linter *l, StrMap *out) {
    // `/** @jsx h */` names the JSX factory; classic-runtime JSX uses React.
    if (l->doc->has_jsx) strmap_put(out, SV_LIT("React"), NULL);
    for (size_t ci = 0; ci < l->doc->parse.comments.len; ci++) {
        const StrView value = l->doc->parse.comments.items[ci].value;
        static const char *const kTags[] = {"@jsx ", "@jsxFrag "};
        for (size_t t = 0; t < 2; t++) {
            const size_t at = sv_find(value, sv_from_cstr(kTags[t]), 0);
            if (at == SV_NPOS) continue;
            size_t i = at + strlen(kTags[t]);
            while (i < value.len && value.ptr[i] == ' ') i++;
            size_t j = i;
            while (j < value.len && is_word_byte(value.ptr[j])) j++;
            if (j > i) strmap_put(out, sv_sub(value, i, j - i), NULL);
        }
    }
}

static bool unused_param_reportable(const Linter *l, const JsVar *v) {
    const JsNode *fn = v->decl;
    if (!fn) return false;
    // A setter's parameter is required by the syntax.
    const JsNode *p = jslsp_parent(l->doc, fn);
    if (p && (p->type == JSN_MethodDefinition || p->type == JSN_Property) && sveq(p->kind, "set")) return false;
    if (!own_signature(l->doc, fn)) return false;
    // An overloaded function's implementation serves every overload's parameter list.
    if (jn_id(fn)) {
        const JsVar *fv = jslsp_decl_var(l->doc, jn_id(fn));
        if (fv && fv->overloaded) return false;
    }
    // after-used (ESLint's default): a parameter is kept for its position when a later one is
    // used. A name destructured out of a parameter has no position to keep.
    if (v->in_pattern) return true;
    for (size_t i = 0; i < v->scope->vars.len; i++) {
        const JsVar *o = v->scope->vars.items[i];
        if (o->kind != JSV_PARAM || o == v || o->ids.len == 0) continue;
        if (o->ids.items[0]->start > v->ids.items[0]->start && o->refs.len) return false;
    }
    return true;
}

static void shadow(Linter *l, const JsVar *v) {
    if (v->kind == JSV_ARGUMENTS || v->kind == JSV_FUNCTION_NAME || v->kind == JSV_CLASS_NAME ||
        v->kind == JSV_PARAM || v->kind == JSV_ENUM_MEMBER || v->ids.len == 0 || !(v->ns & JS_NS_VALUE))
        return;
    const JsScope *s = v->scope;
    if (jslsp_scope_function_like(s)) return;
    for (const JsScope *up = s->parent; up; up = up->parent) {
        const JsVar *o = jslsp_scope_find(up, v->name);
        if (o) {
            if (o->kind == JSV_ARGUMENTS || o->kind == JSV_FUNCTION_NAME || o->kind == JSV_CLASS_NAME ||
                o->ids.len == 0 || !(o->ns & JS_NS_VALUE))
                break;
            if (o->ids.items[0]->start >= v->ids.items[0]->start) break;  // declared later: not shadowed yet
            // `const x = x` style re-reads of the outer one are deliberate.
            Str m = str_from_cstr("'");
            str_append(&m, v->name);
            str_appendf(&m, "' is already declared in the upper scope on line %d.",
                        jslsp_line_of(l->doc, o->ids.items[0]->start) + 1);
            lint_node(l, v->ids.items[0], JS_LSP_SEV_INFORMATION, "no-shadow", str_view(&m));
            str_free(&m);
            break;
        }
        if (jslsp_scope_function_like(up)) break;
    }
}

// A known name `r` is probably a misspelling of, or "".
typedef struct Suggester {
    StrView name;
    int cap;
    StrView best;
    int best_d;
} Suggester;

static void consider(Suggester *s, StrView c) {
    if (sv_eq(c, s->name) || c.len < 3) return;
    const int d = jslsp_edit_distance(s->name, c, s->cap);
    if (d < s->best_d) {
        s->best_d = d;
        s->best = c;
    }
}

static Str suggest(const Linter *l, const JsRef *r) {
    Suggester s;
    s.name = r->id->str;
    Str out = STR_INIT;
    if (s.name.len < 4) return out;
    s.cap = s.name.len <= 6 ? 1 : 2;
    s.best = sv_make("", 0);
    s.best_d = s.cap + 1;
    for (const JsScope *sc = r->from; sc; sc = sc->parent) {
        for (size_t i = 0; i < sc->vars.len; i++) {
            const JsVar *v = sc->vars.items[i];
            if (v->ids.len) consider(&s, v->name);
        }
    }
    for (const UMapNode *g = umap_first(&l->doc->implicit_globals); g; g = g->next) consider(&s, str_view(&g->key));
    const JsApiPtrArray *globals = jslsp_api_globals();
    for (size_t i = 0; i < globals->len; i++) {
        const JsLspApi *a = globals->items[i];
        // The DOM's thousands of interface names are not values anyone misspells; its
        // functions and variables (document, window, fetch) are.
        if (strcmp(a->origin, "dom") == 0 && (strcmp(a->kind, "interface") == 0 || strcmp(a->kind, "type") == 0))
            continue;
        if (strcmp(a->kind, "type") == 0 || strcmp(a->kind, "interface") == 0) continue;
        consider(&s, sv_from_cstr(a->name));
    }
    str_set(&out, s.best);
    return out;
}

static void undefined_names(Linter *l) {
    const JsLspDoc *doc = l->doc;
    // TypeScript: off, as typescript-eslint recommends -- tsc checks every name, with the
    // project's lib and @types, which a single-file analysis cannot see.
    if (l->broken || doc->uses_with_or_eval || doc->typescript) return;
    StrMap suggestion;  // name -> Str
    strmap_init(&suggestion, sizeof(Str));
    // A name the file uses again and again is a global it expects (node's internalBinding,
    // a page's library); a typo happens once or twice.
    StrMap uses;  // name -> int
    strmap_init(&uses, sizeof(int));
    for (size_t i = 0; i < doc->through.len; i++) (*(int *)strmap_put(&uses, doc->through.items[i]->id->str, NULL))++;
    for (size_t i = 0; i < doc->through.len; i++) {
        const JsRef *r = doc->through.items[i];
        const StrView name = r->id->str;
        // Strict code (a module, a class, "use strict") throws on assignment to an undeclared
        // name: that one is reported whether or not it looks like a typo.
        if (r->write && !r->read && r->from->strict && !scope_dynamic(r->from)) {
            if (!jslsp_is_host_global(name) && !jslsp_find_api(name) && !strmap_has(&doc->directives.globals, name))
                lint_node3(l, r->id, JS_LSP_SEV_WARNING, "no-undef", "'", name,
                           "' is not defined (assigning to it throws in strict mode).");
            continue;
        }
        if (*(int *)strmap_get(&uses, name) >= 3) continue;
        if (r->type_of || !r->read) continue;
        if (jslsp_is_host_global(name) || jslsp_find_api(name) || strmap_has(&doc->directives.globals, name) ||
            umap_has(&doc->implicit_globals, name))
            continue;
        if (scope_dynamic(r->from)) continue;
        Str *sug = (Str *)strmap_get(&suggestion, name);
        if (!sug) {
            Str got = suggest(l, r);
            sug = (Str *)strmap_put(&suggestion, name, NULL);
            *sug = got;
        }
        if (sug->len == 0) continue;
        Str m = str_from_cstr("'");
        str_append(&m, name);
        str_append_cstr(&m, "' is not defined. Did you mean '");
        str_append(&m, str_view(sug));
        str_append_cstr(&m, "'?");
        lint_node(l, r->id, JS_LSP_SEV_WARNING, "no-undef", str_view(&m));
        str_free(&m);
    }
    for (size_t i = 0; i < strmap_len(&suggestion); i++) str_free((Str *)strmap_value_at(&suggestion, i));
    strmap_free(&suggestion);
    strmap_free(&uses);
}

static void variables(Linter *l) {
    const JsLspDoc *doc = l->doc;
    StrMap pragmas;
    strmap_init(&pragmas, 1);
    pragma_names(l, &pragmas);
    const bool script = jslsp_global(doc) && jslsp_global(doc)->kind == JSS_GLOBAL;
    for (size_t vi = 0; vi < doc->vars.len; vi++) {
        const JsVar *v = doc->vars.items[vi];
        if (v->ids.len == 0) continue;
        const JsNode *id = v->ids.items[0];
        const StrView name = v->name;
        // -- assignments to things that cannot be assigned --
        for (size_t i = 0; i < v->refs.len; i++) {
            const JsRef *r = v->refs.items[i];
            if (!r->write) continue;
            switch (v->kind) {
                case JSV_CONST:
                case JSV_USING:
                    lint_node3(l, r->id, JS_LSP_SEV_ERROR, "no-const-assign", "'", name, "' is constant.");
                    break;
                case JSV_IMPORT:
                    lint_node3(l, r->id, JS_LSP_SEV_ERROR, "no-import-assign", "'", name, "' is read-only.");
                    break;
                case JSV_FUNCTION:
                    lint_node3(l, r->id, JS_LSP_SEV_WARNING, "no-func-assign", "'", name, "' is a function.");
                    break;
                case JSV_CLASS:
                    lint_node3(l, r->id, JS_LSP_SEV_WARNING, "no-class-assign", "'", name, "' is a class.");
                    break;
                default:
                    break;
            }
        }
        // -- redeclaration --
        if (v->redeclared && (v->kind == JSV_VAR || v->kind == JSV_FUNCTION || v->kind == JSV_PARAM)) {
            for (size_t i = 1; i < v->ids.len; i++)
                lint_node3(l, v->ids.items[i], JS_LSP_SEV_WARNING, "no-redeclare", "'", name, "' is already defined.");
        }
        // -- shadowing, inside one function only --
        shadow(l, v);
        // -- unused --
        if (l->broken) continue;
        if (v->kind == JSV_ARGUMENTS || v->kind == JSV_FUNCTION_NAME || v->kind == JSV_CLASS_NAME) continue;
        if (v->exported || name.len == 0 || name.ptr[0] == '_' || strmap_has(&doc->directives.exported, name) ||
            strmap_has(&pragmas, name))
            continue;
        // TypeScript: declarations of things that exist elsewhere, a parameter that is also a
        // member, an enum member (a property of the enum), a mapped type's key.
        if (v->ambient || v->param_property || v->no_unused || v->kind == JSV_ENUM_MEMBER) continue;
        if (v->rest_sibling) continue;
        if (scope_dynamic(v->scope)) continue;
        // A browser script's top-level names are globals other scripts (and the page) use.
        if (script && v->scope == jslsp_global(doc) && !doc->commonjs) continue;
        const int use = usage(l, v);
        if (use == 1) continue;
        bool assigned = v->has_value;
        for (size_t i = 0; i < v->refs.len; i++) assigned = assigned || v->refs.items[i]->write;
        const bool valued = v->kind == JSV_VAR || v->kind == JSV_LET || v->kind == JSV_CONST ||
                            v->kind == JSV_USING || v->kind == JSV_CATCH_PARAM;
        Str msg = str_from_cstr("'");
        str_append(&msg, name);
        str_append_cstr(&msg, "' is ");
        str_append_cstr(&msg, assigned && valued ? "assigned a value" : "defined");
        str_append_cstr(&msg, use == 2 ? " but only used as a type." : " but never used.");
        const StrView mv = str_view(&msg);
        if (v->kind == JSV_TYPE_PARAM) {
            JsLspDiag *d = lint_node(l, id, JS_LSP_SEV_HINT, "no-unused-vars", mv);
            if (d) d->unnecessary = true;
            str_free(&msg);
            continue;
        }
        if (v->kind == JSV_PARAM) {
            if (unused_param_reportable(l, v)) {
                JsLspDiag *d = lint_node(l, id, JS_LSP_SEV_HINT, "no-unused-vars", mv);
                if (d) d->unnecessary = true;
            }
            str_free(&msg);
            continue;
        }
        if (v->kind == JSV_CATCH_PARAM) {
            JsLspDiag *d = lint_node(l, id, JS_LSP_SEV_HINT, "no-unused-vars", mv);
            if (d) d->unnecessary = true;
            str_free(&msg);
            continue;
        }
        // Where ESLint reports it: the last assignment in the variable's own function (so an
        // eslint-disable-next-line above that assignment applies), else the declaration.
        const JsNode *at = id;
        const JsScope *home = v->scope;
        while (home && !jslsp_scope_function_like(home)) home = home->parent;
        for (size_t i = 0; i < v->ids.len; i++) {
            const JsNode *other = v->ids.items[i];
            const JsNode *p = jslsp_parent(doc, other);
            if (p && p->type == JSN_VariableDeclarator && jn_id(p) == other && jn_init(p) && other->start > at->start)
                at = other;
        }
        for (size_t i = 0; i < v->refs.len; i++) {
            const JsRef *r = v->refs.items[i];
            if (!r->write) continue;
            const JsScope *f = r->from;
            while (f && !jslsp_scope_function_like(f)) f = f->parent;
            if (f == home && r->id->start > at->start) at = r->id;
        }
        JsLspDiag *d = lint_node(l, at, JS_LSP_SEV_WARNING, "no-unused-vars", mv);
        if (d) d->unnecessary = true;
        str_free(&msg);
    }
    strmap_free(&pragmas);
    undefined_names(l);
}

// ---- the tree ----

static void unreachable(Linter *l, JsNodeList list) {
    for (uint32_t i = 0; i < list.count; i++) {
        if (!terminates(list.items[i])) continue;
        uint32_t first = UINT32_MAX, last = 0;
        for (uint32_t j = i + 1; j < list.count; j++) {
            if (inert(list.items[j])) continue;
            if (first == UINT32_MAX) first = list.items[j]->start;
            last = list.items[j]->end;
        }
        if (first != UINT32_MAX) {
            JsLspDiag *d = lint(l, first, last, JS_LSP_SEV_WARNING, "no-unreachable", SV_LIT("Unreachable code."));
            if (d) d->unnecessary = true;
        }
        return;
    }
}

static void empty_block(Linter *l, const JsNode *n) {
    if (jn_body_list(n).count) return;
    const JsNode *p = jslsp_parent(l->doc, n);
    if (is_function(p)) return;
    // ESLint reports an empty catch too; the try it belongs to is the anchor.
    if (has_comment_in(l->doc, n->start, n->end)) return;
    lint_node(l, n, JS_LSP_SEV_INFORMATION, "no-empty", SV_LIT("Empty block statement."));
}

static void switch_stmt(Linter *l, const JsNode *n) {
    const JsNodeList cases = jn_cases(n);
    if (cases.count == 0 && !has_comment_in(l->doc, n->start, n->end))
        lint_node(l, n, JS_LSP_SEV_INFORMATION, "no-empty", SV_LIT("Empty switch statement."));
    if (is_global_nan(l->doc, jn_discriminant(n)))
        lint_node(l, jn_discriminant(n), JS_LSP_SEV_WARNING, "use-isnan",
                  SV_LIT("'switch(NaN)' can never match a case clause. Use Number.isNaN instead of the switch."));
    JsNodePtrArray seen = ARRAY_INIT;
    for (uint32_t i = 0; i < cases.count; i++) {
        const JsNode *c = cases.items[i];
        if (!c || !jn_test(c)) continue;
        if (is_global_nan(l->doc, jn_test(c)))
            lint_node(l, jn_test(c), JS_LSP_SEV_WARNING, "use-isnan",
                      SV_LIT("'case NaN' can never match. Use Number.isNaN before the switch."));
        bool dup = false;
        for (size_t k = 0; k < seen.len; k++) {
            if (jslsp_same_node(seen.items[k], jn_test(c), true)) dup = true;
        }
        if (dup)
            lint(l, c->start, jn_test(c)->end, JS_LSP_SEV_WARNING, "no-duplicate-case",
                 SV_LIT("Duplicate case label."));
        else
            array_push(&seen, jn_test(c));
    }
    array_free(&seen);
}

typedef struct Seen {
    bool init, get, set;
} Seen;

static bool seen_dup(Seen *s, StrView kind) {
    bool dup = false;
    if (sveq(kind, "get")) {
        dup = s->init || s->get;
        s->get = true;
    } else if (sveq(kind, "set")) {
        dup = s->init || s->set;
        s->set = true;
    } else {
        dup = s->init || s->get || s->set;
        s->init = true;
    }
    return dup;
}

static void dupe_keys(Linter *l, const JsNode *n) {
    StrMap seen;
    strmap_init(&seen, sizeof(Seen));
    Str key = STR_INIT;
    const JsNodeList props = jn_properties(n);
    for (uint32_t i = 0; i < props.count; i++) {
        const JsNode *p = props.items[i];
        if (!p || p->type != JSN_Property) continue;
        if (!key_name(p, &key)) continue;
        if (sveq(str_view(&key), "__proto__") && !jn_has(p, JS_FLAG_SHORTHAND) && !jn_has(p, JS_FLAG_METHOD))
            continue;
        Seen *s = (Seen *)strmap_put(&seen, str_view(&key), NULL);
        if (seen_dup(s, p->kind))
            lint_node3(l, jn_key(p), JS_LSP_SEV_WARNING, "no-dupe-keys", "Duplicate key '", str_view(&key), "'.");
    }
    str_free(&key);
    strmap_free(&seen);
}

static void dupe_class_members(Linter *l, const JsNode *n) {
    StrMap seen;
    strmap_init(&seen, sizeof(Seen));
    Str key = STR_INIT;
    Str slot = STR_INIT;
    const JsNodeList ms = jn_body_list(n);
    for (uint32_t i = 0; i < ms.count; i++) {
        const JsNode *m = ms.items[i];
        if (!m || (m->type != JSN_MethodDefinition && m->type != JSN_PropertyDefinition)) continue;
        if (m->type == JSN_MethodDefinition && sveq(m->kind, "constructor")) continue;
        // TypeScript: overload signatures and `declare` fields describe a member, they are not one.
        if (jn_value(m) && jn_value(m)->type == JSN_TSEmptyBodyFunctionExpression) continue;
        if (jn_has_ts(m, JS_TS_DECLARE)) continue;
        if (!key_name(m, &key)) continue;
        str_set(&slot, jn_has(m, JS_FLAG_STATIC) ? SV_LIT("static ") : SV_LIT(""));
        str_append(&slot, str_view(&key));
        Seen *s = (Seen *)strmap_put(&seen, str_view(&slot), NULL);
        if (seen_dup(s, m->kind))
            lint_node3(l, jn_key(m), JS_LSP_SEV_WARNING, "no-dupe-class-members", "Duplicate name '",
                       str_view(&key), "'.");
    }
    str_free(&key);
    str_free(&slot);
    strmap_free(&seen);
}

static void binary(Linter *l, const JsNode *n) {
    const StrView op = n->op;
    const bool compare = sveq(op, "==") || sveq(op, "===") || sveq(op, "!=") || sveq(op, "!==") || sveq(op, "<") ||
                         sveq(op, ">") || sveq(op, "<=") || sveq(op, ">=");
    if (compare && (is_global_nan(l->doc, jn_left(n)) || is_global_nan(l->doc, jn_right(n))))
        lint_node(l, n, JS_LSP_SEV_WARNING, "use-isnan", SV_LIT("Use the isNaN function to compare with NaN."));
    // `x !== x` is the classic NaN test; only the comparisons that can never be useful.
    if (compare && !sveq(op, "!==") && !sveq(op, "!=") && jslsp_same_node(jn_left(n), jn_right(n), false) &&
        plain_chain(jn_left(n)))
        lint_node(l, n, JS_LSP_SEV_WARNING, "no-self-compare", SV_LIT("Comparing to itself is potentially pointless."));
    if (sveq(op, "==") || sveq(op, "===") || sveq(op, "!=") || sveq(op, "!==")) {
        for (int side = 0; side < 2; side++) {
            const JsNode *t = side ? jn_right(n) : jn_left(n);
            const JsNode *v = side ? jn_left(n) : jn_right(n);
            if (!t || t->type != JSN_UnaryExpression || !sveq(t->op, "typeof") || !v) continue;
            if (v->type == JSN_Literal && v->lit == JS_LIT_STRING && !is_typeof_value(v->str2))
                lint_node(l, v, JS_LSP_SEV_WARNING, "valid-typeof", SV_LIT("Invalid typeof comparison value."));
        }
    }
    if ((sveq(op, "in") || sveq(op, "instanceof")) && jn_left(n) && jn_left(n)->type == JSN_UnaryExpression &&
        sveq(jn_left(n)->op, "!") && jn_left(n)->start == n->start)
        lint_node3(l, jn_left(n), JS_LSP_SEV_WARNING, "no-unsafe-negation", "Unexpected negating the left operand of '",
                   op, "' operator.");
}

static void self_assign(Linter *l, const JsNode *left, const JsNode *right) {
    if (!left || !right) return;
    if (left->type == JSN_Identifier && right->type == JSN_Identifier) {
        if (sv_eq(left->str, right->str))
            lint_node3(l, right, JS_LSP_SEV_WARNING, "no-self-assign", "'", right->str, "' is assigned to itself.");
        return;
    }
    if (left->type == JSN_MemberExpression && plain_chain(left) && plain_chain(right) &&
        jslsp_same_node(left, right, false)) {
        lint_node3(l, right, JS_LSP_SEV_WARNING, "no-self-assign", "'", jslsp_slice(l->doc, right->start, right->end),
                   "' is assigned to itself.");
        return;
    }
    if (left->type == JSN_ArrayPattern && right->type == JSN_ArrayExpression) {
        const uint32_t ln = jn_elements(left).count, rn = jn_elements(right).count;
        const uint32_t n = ln < rn ? ln : rn;
        for (uint32_t i = 0; i < n; i++) {
            const JsNode *a = jn_elements(left).items[i], *b = jn_elements(right).items[i];
            if (!a || !b || b->type == JSN_SpreadElement) break;
            self_assign(l, a, b);
        }
    }
}

static void dupe_args(Linter *l, const JsNode *fn) {
    const JsScope *const *sc = (const JsScope *const *)intmap_get(&l->fn_scope, pk(fn));
    if (sc && (*sc)->strict) return;
    const JsNodeList ps = jn_params(fn);
    for (uint32_t i = 0; i < ps.count; i++) {
        const JsNode *p = ps.items[i];
        if (!p || p->type != JSN_Identifier) return;  // not simple: the parser rejects duplicates
    }
    StrMap seen;
    strmap_init(&seen, 1);
    for (uint32_t i = 0; i < ps.count; i++) {
        const JsNode *p = ps.items[i];
        bool added = false;
        strmap_put(&seen, p->str, &added);
        if (!added) lint_node3(l, p, JS_LSP_SEV_WARNING, "no-dupe-args", "Duplicate param '", p->str, "'.");
    }
    strmap_free(&seen);
}

static void check(Linter *l, const JsNode *n) {
    switch (n->type) {
        case JSN_Program:
        case JSN_StaticBlock:
            unreachable(l, jn_body_list(n));
            break;
        case JSN_BlockStatement:
            unreachable(l, jn_body_list(n));
            empty_block(l, n);
            break;
        case JSN_SwitchCase:
            unreachable(l, jn_consequent_list(n));
            break;
        case JSN_SwitchStatement:
            switch_stmt(l, n);
            break;
        case JSN_ObjectExpression:
            dupe_keys(l, n);
            break;
        case JSN_ClassBody:
            dupe_class_members(l, n);
            break;
        case JSN_BinaryExpression:
            binary(l, n);
            break;
        case JSN_AssignmentExpression:
            if (sveq(n->op, "=") || sveq(n->op, "&&=") || sveq(n->op, "||=") || sveq(n->op, "?\?="))
                self_assign(l, jn_left(n), jn_right(n));
            break;
        case JSN_FunctionDeclaration:
        case JSN_FunctionExpression:
        case JSN_ArrowFunctionExpression:
            dupe_args(l, n);
            break;
        default:
            break;
    }
}

static void walk(Linter *l) {
    JsNodePtrArray stack = ARRAY_INIT;
    JsNodePtrArray kids = ARRAY_INIT;
    array_push(&stack, l->doc->parse.program);
    while (stack.len) {
        const JsNode *n = array_pop(&stack);
        check(l, n);
        js_collect_children(n, &kids);
        for (size_t i = kids.len; i-- > 0;) array_push(&stack, kids.items[i]);
    }
    array_free(&stack);
    array_free(&kids);
}

static int cmp_diag(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const JsLspDiag *a = (const JsLspDiag *)pa, *b = (const JsLspDiag *)pb;
    if (a->range.line != b->range.line) return a->range.line < b->range.line ? -1 : 1;
    if (a->range.col != b->range.col) return a->range.col < b->range.col ? -1 : 1;
    return 0;
}

static void linter_run(Linter *l) {
    const JsLspDoc *doc = l->doc;
    const JsParseResult *pr = &doc->parse;
    if (!doc->lint) return;
    if (pr->errors.len) {
        const JsError *e = &pr->errors.items[0];
        uint32_t a = e->offset, b = e->offset;
        while (b < doc->text.len && is_word_byte(doc->text.ptr[b])) b++;
        if (b == a && a < doc->text.len && doc->text.ptr[a] != '\n') b = a + 1;
        add(l, a, b, JS_LSP_SEV_ERROR, "syntax-error", str_view(&e->message));
    }
    for (size_t i = 0; i < doc->scopes.len; i++) {
        const JsScope *sc = doc->scopes.items[i];
        if (sc->kind == JSS_FUNCTION && sc->node) *(const JsScope **)intmap_put(&l->fn_scope, pk(sc->node), NULL) = sc;
    }
    l->broken = pr->has_error;
    l->cut = l->broken ? pr->first_error_offset : UINT32_MAX;
    if (!pr->program) return;
    variables(l);
    walk(l);
    sort_stable(l->out.items, l->out.len, sizeof(JsLspDiag), cmp_diag, NULL);
}

void js_lsp_diagnostics(const JsLspDoc *doc, JsLspDiagArray *out) {
    Linter l;
    memset(&l, 0, sizeof l);
    l.doc = doc;
    l.cut = UINT32_MAX;
    intmap_init(&l.fn_scope, sizeof(const JsScope *));
    linter_run(&l);
    intmap_free(&l.fn_scope);
    for (size_t i = 0; i < l.out.len; i++) array_push(out, l.out.items[i]);
    array_free(&l.out);
}

void js_lsp_diags_free(JsLspDiagArray *a) {
    for (size_t i = 0; i < a->len; i++) {
        str_free(&a->items[i].code);
        str_free(&a->items[i].message);
    }
    array_free(a);
}

void js_lsp_format_diagnostic(Str *out, StrView path, const JsLspDiag *d) {
    const char *sev = d->severity == JS_LSP_SEV_ERROR         ? "error"
                      : d->severity == JS_LSP_SEV_WARNING     ? "warning"
                      : d->severity == JS_LSP_SEV_INFORMATION ? "info"
                                                              : "hint";
    str_append(out, path);
    str_appendf(out, ":%d:%d: %s: ", d->range.line + 1, d->range.col + 1, sev);
    str_append(out, str_view(&d->message));
    str_append_cstr(out, " [");
    str_append(out, str_view(&d->code));
    str_push(out, ']');
}

bool js_lsp_diagnostic_fails(const JsLspDiag *d) {
    return d->severity == JS_LSP_SEV_ERROR || d->severity == JS_LSP_SEV_WARNING;
}
