// mep's JavaScript language server, analysis half: hover, completion,
// signature help, definition/references/rename, outline and folding. See
// js_lsp.h; the scope model is js_lsp_internal.h.
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "js_lsp_internal.h"

static StrView V(const Str *s) { return str_view(s); }
static StrView C(const char *s) { return sv_from_cstr(s); }

static bool is_word_byte(char c) {
    const unsigned char u = (unsigned char)c;
    return isalnum(u) || c == '_' || c == '$' || u >= 0x80;
}

static bool is_function(const JsNode *n) {
    return n && (n->type == JSN_FunctionDeclaration || n->type == JSN_FunctionExpression ||
                 n->type == JSN_ArrowFunctionExpression);
}

static bool strlist_has(const StrList *l, StrView s) {
    for (size_t i = 0; i < l->len; i++) {
        if (sv_eq(V(&l->items[i]), s)) return true;
    }
    return false;
}

static void strlist_copy(StrList *dst, const StrList *src) {
    strlist_free(dst);
    for (size_t i = 0; i < src->len; i++) strlist_push(dst, V(&src->items[i]));
}

// std::string::rfind(c, pos): the last `c` at or before `pos`.
static size_t rfind_char_at(StrView s, char c, size_t pos) {
    if (s.len == 0) return SV_NPOS;
    size_t i = pos < s.len - 1 ? pos : s.len - 1;
    for (;;) {
        if (s.ptr[i] == c) return i;
        if (i == 0) return SV_NPOS;
        i--;
    }
}

static Str one_line(StrView s, size_t max) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (c == '\n' || c == '\t' || c == ' ' || c == '\r') {
            space = out.len != 0;
            continue;
        }
        if (space) str_push(&out, ' ');
        space = false;
        str_push(&out, c);
    }
    if (out.len > max) {
        size_t cut = max - 3;
        // Do not cut a UTF-8 sequence in half.
        while (cut > 0 && ((unsigned char)out.ptr[cut] & 0xC0) == 0x80) cut--;
        str_truncate(&out, cut);
        str_append_cstr(&out, "...");
    }
    return out;
}

static void append_one_line(Str *out, StrView s, size_t max) {
    Str t = one_line(s, max);
    str_append(out, V(&t));
    str_free(&t);
}

static StrView slice(const JsLspDoc *doc, uint32_t a, uint32_t b) { return jslsp_slice(doc, a, b); }

static StrView text_of(const JsLspDoc *doc) { return str_view(&doc->text); }

typedef ARRAY(const JsNode *) NodeList;

// The innermost nodes containing off, outermost first.
static void path_at(const JsLspDoc *doc, uint32_t off, NodeList *path) {
    const JsNode *n = doc->parse.program;
    JsNodePtrArray kids = ARRAY_INIT;
    while (n) {
        array_push(path, n);
        js_collect_children(n, &kids);
        const JsNode *next = NULL;
        for (size_t i = 0; i < kids.len; i++) {
            const JsNode *k = kids.items[i];
            if (k->start <= off && off <= k->end && k->end > k->start) next = k;
        }
        n = next;
    }
    array_free(&kids);
}

static bool in_comment_or_string(const JsLspDoc *doc, uint32_t off) {
    for (size_t i = 0; i < doc->parse.comments.len; i++) {
        const JsComment *c = &doc->parse.comments.items[i];
        if (c->start < off && (off < c->end || (!c->block && off == c->end))) return true;
        if (c->start >= off) break;
    }
    NodeList path = ARRAY_INIT;
    path_at(doc, off, &path);
    bool r = false;
    if (path.len) {
        const JsNode *n = array_last(&path);
        if (n->type == JSN_Literal && (n->lit == JS_LIT_STRING || n->lit == JS_LIT_REGEXP))
            r = off > n->start && off < n->end;
        else if (n->type == JSN_TemplateElement || n->type == JSN_JSXText)
            r = true;
    }
    array_free(&path);
    return r;
}

static void append_params_text(Str *s, const JsLspDoc *doc, const JsNode *fn) {
    str_push(s, '(');
    bool first = true;
    for (uint32_t i = 0; i < jn_params(fn).count; i++) {
        const JsNode *p = jn_params(fn).items[i];
        if (!p) continue;
        if (!first) str_append_cstr(s, ", ");
        append_one_line(s, slice(doc, p->start, p->end), 40);
        first = false;
    }
    str_push(s, ')');
}

static Str params_text(const JsLspDoc *doc, const JsNode *fn) {
    Str s = STR_INIT;
    append_params_text(&s, doc, fn);
    return s;
}

// TypeScript: the `<T>` of a declaration and the `: R` of a function, as written ("" in JavaScript).
static void append_type_params_text(Str *out, const JsLspDoc *doc, const JsNode *n) {
    const JsNode *tp = n ? jn_typeParameters(n) : NULL;
    if (tp) append_one_line(out, slice(doc, tp->start, tp->end), 60);
}

// `t` with a leading ':' and then spaces dropped, as ": t" ("" when nothing is left), appended.
static void append_colon_type(Str *out, Str *t) {
    StrView v = V(t);
    if (v.len && v.ptr[0] == ':') v = sv_tail(v, 1);
    while (v.len && v.ptr[0] == ' ') v = sv_tail(v, 1);
    if (v.len) {
        str_append_cstr(out, ": ");
        str_append(out, v);
    }
    str_free(t);
}

static void append_return_text(Str *out, const JsLspDoc *doc, const JsNode *fn) {
    const JsNode *rt = fn ? jn_returnType(fn) : NULL;
    if (!rt) return;
    // A TSTypeAnnotation starts at its `:` (or an arrow type's `=>`).
    Str t = one_line(slice(doc, rt->start, rt->end), 60);
    append_colon_type(out, &t);
}

// `: T` of a declared identifier, as written ("" when it has none).
static void append_annotation_text(Str *out, const JsLspDoc *doc, const JsNode *id) {
    const JsNode *a = id ? jn_typeAnnotation(id) : NULL;
    if (!a) return;
    Str t = one_line(slice(doc, a->start, a->end), 70);
    append_colon_type(out, &t);
}

static Str annotation_text(const JsLspDoc *doc, const JsNode *id) {
    Str s = STR_INIT;
    append_annotation_text(&s, doc, id);
    return s;
}

static void append_function_head(Str *s, const JsLspDoc *doc, const JsNode *fn, StrView name) {
    if (jn_has(fn, JS_FLAG_ASYNC)) str_append_cstr(s, "async ");
    if (fn->type == JSN_ArrowFunctionExpression) {
        str_append(s, name);
        append_type_params_text(s, doc, fn);
        append_params_text(s, doc, fn);
        append_return_text(s, doc, fn);
        str_append_cstr(s, " => ...");
        return;
    }
    str_append_cstr(s, "function");
    if (jn_has(fn, JS_FLAG_GENERATOR)) str_append_cstr(s, "*");
    str_push(s, ' ');
    str_append(s, name);
    append_type_params_text(s, doc, fn);
    append_params_text(s, doc, fn);
    append_return_text(s, doc, fn);
}

static const char *fence(const JsLspDoc *doc) { return doc->typescript ? "```ts\n" : "```js\n"; }

static const char *origin_note(const JsLspApi *a) {
    if (strcmp(a->origin, "es") == 0) return "*ECMAScript*";
    if (strcmp(a->origin, "dom") == 0) return "*DOM*";
    return "*Node.js*";
}

// "Array.prototype.map" -> "Array.prototype.map" as written in code: "map".
static StrView api_short_name(const JsLspApi *a) {
    const StrView n = C(a->name);
    const size_t dot = sv_rfind_char(n, '.');
    return dot == SV_NPOS ? n : sv_tail(n, dot + 1);
}

static void api_hover_each_line(Str *out, StrView sig, StrView prefix1, const char *prefix2) {
    if (sig.len == 0) {
        str_append(out, prefix1);
        str_append_cstr(out, prefix2);
        str_append_cstr(out, "(...)\n");
        return;
    }
    size_t i = 0;
    while (i <= sig.len) {
        size_t nl = sv_find_char(sig, '\n', i);
        if (nl == SV_NPOS) nl = sig.len;
        str_append(out, prefix1);
        str_append_cstr(out, prefix2);
        str_append(out, sv_sub(sig, i, nl - i));
        str_push(out, '\n');
        i = nl + 1;
    }
}

static Str api_hover(const JsLspApi *a) {
    Str out = str_from_cstr("```ts\n");
    const StrView sig = C(a->signature);
    const StrView kind = C(a->kind);
    if (sv_eq_cstr(kind, "function")) {
        api_hover_each_line(&out, sig, C("function "), a->name);
    } else if (sv_eq_cstr(kind, "method")) {
        api_hover_each_line(&out, sig, C("(method) "), a->name);
    } else if (sv_eq_cstr(kind, "property") || sv_eq_cstr(kind, "variable")) {
        str_append_cstr(&out, sv_eq_cstr(kind, "property") ? "(property) " : "var ");
        str_append_cstr(&out, a->name);
        if (sig.len) {
            str_append_cstr(&out, ": ");
            str_append(&out, sig);
        }
        str_push(&out, '\n');
    } else if (sv_eq_cstr(kind, "class")) {
        str_append_cstr(&out, "class ");
        str_append_cstr(&out, a->name);
        str_push(&out, '\n');
    } else {
        str_append_cstr(&out, a->kind);
        str_push(&out, ' ');
        str_append_cstr(&out, a->name);
        str_push(&out, '\n');
    }
    str_append_cstr(&out, "```");
    if (a->doc[0]) {
        str_append_cstr(&out, "\n\n");
        str_append_cstr(&out, a->doc);
    }
    str_append_cstr(&out, "\n\n");
    str_append_cstr(&out, origin_note(a));
    return out;
}

static bool api_members_empty(StrView owner) {
    const JsApiPtrArray *m = jslsp_api_members(owner);
    return !m || m->len == 0;
}

// The receiver's owner in the vocabulary: "Math" for Math's statics, "Array.prototype" for an
// array, "" when unknown.
static Str owner_of(const JsLspDoc *doc, const JsNode *obj) {
    Str out = STR_INIT;
    if (!obj) return out;
    if (obj->type == JSN_Identifier) {
        const JsRef *r = jslsp_id_ref(doc, obj);
        const bool local = r && r->var;
        if (!local && !api_members_empty(obj->str)) {
            str_set(&out, obj->str);
            return out;
        }
    }
    if (obj->type == JSN_MemberExpression && !jn_has(obj, JS_FLAG_COMPUTED) && jn_property(obj)) {
        // window.JSON, self.Math
        Str inner = owner_of(doc, jn_object(obj));
        if (inner.len) {
            Str chain = STR_INIT;
            str_append(&chain, V(&inner));
            str_push(&chain, '.');
            str_append(&chain, jn_property(obj)->str);
            str_free(&inner);
            if (!api_members_empty(V(&chain))) return chain;
            str_free(&chain);
        }
        str_free(&inner);
    }
    Str t = jslsp_infer_type(doc, obj, 0);
    if (t.len) {
        str_append_cstr(&t, ".prototype");
        return t;
    }
    str_free(&t);
    return out;
}

static bool ends_with_prototype(StrView s) {
    return s.len > 10 && sv_ends_with(s, C(".prototype"));
}

// Inherited members: the vocabulary lists each interface's own; walk the usual chains.
static void owner_chain(StrView owner, StrList *out) {
    strlist_push(out, owner);
    static const size_t kSuffix = 10;  // ".prototype"
    if (!ends_with_prototype(owner)) return;
    const StrView t = sv_sub(owner, 0, owner.len - kSuffix);
    static const struct {
        const char *name;
        const char *parents[5];
    } kParents[] = {
        {"Document", {"Node", "EventTarget", NULL}},
        {"Element", {"Node", "EventTarget", NULL}},
        {"HTMLCanvasElement", {"HTMLElement", "Element", "Node", "EventTarget", NULL}},
        {"HTMLElement", {"Element", "Node", "EventTarget", NULL}},
        {"HTMLInputElement", {"HTMLElement", "Element", "Node", "EventTarget", NULL}},
        {"Node", {"EventTarget", NULL}},
        {"Window", {"EventTarget", NULL}},
    };
    int found = -1;
    for (size_t i = 0; i < sizeof kParents / sizeof kParents[0]; i++) {
        if (sv_eq_cstr(t, kParents[i].name)) found = (int)i;
    }
    if (found >= 0) {
        for (const char *const *p = kParents[found].parents; *p; p++) {
            Str s = str_from_cstr(*p);
            str_append_cstr(&s, ".prototype");
            strlist_push(out, V(&s));
            str_free(&s);
        }
    } else if (sv_starts_with(t, C("HTML")) && t.len > 11 && sv_ends_with(t, C("Element"))) {
        static const char *const kHtml[] = {"HTMLElement.prototype", "Element.prototype", "Node.prototype",
                                            "EventTarget.prototype"};
        for (size_t i = 0; i < 4; i++) strlist_push_cstr(out, kHtml[i]);
    }
    if (!sv_eq_cstr(t, "Object")) strlist_push_cstr(out, "Object.prototype");
}

static void push_owner(StrList *out, StrView o) {
    if (o.len && !strlist_has(out, o)) strlist_push(out, o);
}

// Every vocabulary owner whose members a receiver has: a global's own ("document.title",
// "Math.max"), then its type's prototype chain.
static void owners_of(const JsLspDoc *doc, const JsNode *obj, StrList *out) {
    Str direct = owner_of(doc, obj);
    if (direct.len && !ends_with_prototype(V(&direct))) push_owner(out, V(&direct));
    str_free(&direct);
    Str t = jslsp_infer_type(doc, obj, 0);
    if (t.len) {
        str_append_cstr(&t, ".prototype");
        StrList chain = STRLIST_INIT;
        owner_chain(V(&t), &chain);
        for (size_t i = 0; i < chain.len; i++) push_owner(out, V(&chain.items[i]));
        strlist_free(&chain);
    }
    str_free(&t);
}

// Appends OwnersOfType(t).
static void owners_of_type(StrView t, StrList *out) {
    if (t.len == 0) return;
    Str s = str_from(t);
    str_append_cstr(&s, ".prototype");
    owner_chain(V(&s), out);
    str_free(&s);
}

static const JsLspApi *find_api2(StrView a, StrView b) {
    Str s = str_from(a);
    str_push(&s, '.');
    str_append(&s, b);
    const JsLspApi *r = jslsp_find_api(V(&s));
    str_free(&s);
    return r;
}

static const JsLspApi *find_in_owners(const StrList *owners, StrView name) {
    for (size_t i = 0; i < owners->len; i++) {
        const JsLspApi *a = find_api2(V(&owners->items[i]), name);
        if (a) return a;
    }
    return NULL;
}

// When the receiver's type is unknown: the prototype member of that name from the most common
// built-in classes, if exactly one family has it.
static const JsLspApi *guess_member_api(StrView name) {
    static const char *const kClasses[] = {"Array", "String", "Promise", "Map", "Set", "Object", "Number", "Function",
                                           "RegExp", "Date", "Element", "HTMLElement", "Node", "EventTarget",
                                           "Document"};
    for (size_t i = 0; i < sizeof kClasses / sizeof kClasses[0]; i++) {
        Str s = str_from_cstr(kClasses[i]);
        str_append_cstr(&s, ".prototype");
        const JsLspApi *a = find_api2(V(&s), name);
        str_free(&s);
        if (a) return a;
    }
    return NULL;
}

// ---- the file's own members ----

typedef struct MemberDef {
    Str name;
    const JsNode *key;    // the name's node
    const JsNode *value;  // the value (function for a method)
    const JsNode *owner;  // Property / MethodDefinition / PropertyDefinition / AssignmentExpression
} MemberDef;

typedef ARRAY(MemberDef) MemberDefArray;

static void member_push(MemberDefArray *out, StrView name, const JsNode *key, const JsNode *value,
                        const JsNode *owner) {
    MemberDef m;
    m.name = str_from(name);
    m.key = key;
    m.value = value;
    m.owner = owner;
    array_push(out, m);
}

static void members_free(MemberDefArray *a) {
    for (size_t i = 0; i < a->len; i++) str_free(&a->items[i].name);
    array_free(a);
}

static void object_members(const JsNode *obj, MemberDefArray *out) {
    if (!obj || obj->type != JSN_ObjectExpression) return;
    for (uint32_t i = 0; i < jn_properties(obj).count; i++) {
        const JsNode *p = jn_properties(obj).items[i];
        if (!p || p->type != JSN_Property || jn_has(p, JS_FLAG_COMPUTED) || !jn_key(p)) continue;
        const JsNode *k = jn_key(p);
        const StrView name = k->type == JSN_Identifier                          ? k->str
                             : (k->type == JSN_Literal && k->lit == JS_LIT_STRING) ? k->str2
                                                                                 : sv_make(NULL, 0);
        if (name.len == 0) continue;
        member_push(out, name, k, jn_value(p), p);
    }
}

static void class_members(const JsNode *cls, bool statics, MemberDefArray *out) {
    if (!cls || !jn_body(cls)) return;
    const JsNodeList *list = &jn_body_list(jn_body(cls));
    for (uint32_t i = 0; i < list->count; i++) {
        const JsNode *m = list->items[i];
        if (!m) continue;
        // TypeScript: `constructor(private x: T)` declares a member x.
        if (!statics && m->type == JSN_MethodDefinition && sv_eq_cstr(m->kind, "constructor") && jn_value(m)) {
            const JsNodeList *ps = &jn_params(jn_value(m));
            for (uint32_t j = 0; j < ps->count; j++) {
                const JsNode *pp = ps->items[j];
                if (!pp || pp->type != JSN_TSParameterProperty) continue;
                const JsNode *id = jn_parameter(pp);
                if (id && id->type == JSN_AssignmentPattern) id = jn_left(id);
                if (id && id->type == JSN_Identifier) member_push(out, id->str, id, NULL, pp);
            }
        }
        if (m->type != JSN_MethodDefinition && m->type != JSN_PropertyDefinition &&
            m->type != JSN_TSAbstractMethodDefinition && m->type != JSN_TSAbstractPropertyDefinition &&
            m->type != JSN_AccessorProperty)
            continue;
        if (jn_has(m, JS_FLAG_COMPUTED) || !jn_key(m) || sv_eq_cstr(m->kind, "constructor")) continue;
        if (jn_has(m, JS_FLAG_STATIC) != statics) continue;
        const JsNode *k = jn_key(m);
        Str name = str_from(k->str);
        if (k->type == JSN_PrivateIdentifier) str_insert(&name, 0, C("#"));
        if (k->type == JSN_Literal) str_set(&name, k->str2);
        if (name.len) member_push(out, V(&name), k, jn_value(m), m);
        str_free(&name);
    }
}

// TypeScript: the members an interface or object type literal declares (and its merged
// declarations': every `interface X` of the same variable).
static void type_members(const JsNode *body, MemberDefArray *out) {
    if (!body) return;
    // TSInterfaceBody's body and a type literal's members are the same slot (list[0]).
    const JsNodeList *list = &jn_members(body);
    for (uint32_t i = 0; i < list->count; i++) {
        const JsNode *m = list->items[i];
        if (!m || (m->type != JSN_TSPropertySignature && m->type != JSN_TSMethodSignature)) continue;
        if (jn_has(m, JS_FLAG_COMPUTED) || !jn_key(m)) continue;
        const JsNode *k = jn_key(m);
        const StrView name = k->type == JSN_Identifier                          ? k->str
                             : (k->type == JSN_Literal && k->lit == JS_LIT_STRING) ? k->str2
                                                                                 : sv_make(NULL, 0);
        if (name.len) member_push(out, name, k, NULL, m);
    }
}

// The declared type of a variable (`x: Foo`, `x: {a: 1}`), as the node of its annotation's type.
static const JsNode *declared_type(const JsVar *v) {
    if (!v || v->ids.len == 0) return NULL;
    const JsNode *a = jn_typeAnnotation(v->ids.items[0]);
    return a && a->type == JSN_TSTypeAnnotation ? jn_typeAnnotation(a) : NULL;
}

static const JsNode *class_of_var(const JsVar *v) {
    if (!v) return NULL;
    if (v->kind == JSV_CLASS && v->decl) return v->decl;
    if (v->init && v->init->type == JSN_ClassExpression) return v->init;
    return NULL;
}

static const JsNode *enclosing_class(const JsLspDoc *doc, const JsNode *n) {
    // `this` inside a method (not inside a nested non-arrow function) is the class's instance.
    for (const JsNode *p = jslsp_parent(doc, n); p; p = jslsp_parent(doc, p)) {
        if (p->type == JSN_ClassBody) return jslsp_parent(doc, p);
        if (p->type == JSN_FunctionDeclaration) return NULL;
        if (p->type == JSN_FunctionExpression) {
            const JsNode *pp = jslsp_parent(doc, p);
            if (!pp || pp->type != JSN_MethodDefinition) return NULL;
        }
    }
    return NULL;
}

static const JsVar *var_of_expr(const JsLspDoc *doc, const JsNode *e) {
    if (!e || e->type != JSN_Identifier) return NULL;
    const JsRef *r = jslsp_id_ref(doc, e);
    if (r) return r->var;
    return jslsp_decl_var(doc, e);  // a declaring identifier
}

// The members the file gives the value of `obj`: an object literal's keys, a class's members,
// `obj.x = ...` assignments, and for `this` the enclosing class's members and `this.x = `.
static void file_members(const JsLspDoc *doc, const JsNode *obj, MemberDefArray *out) {
    if (!obj) return;
    const JsVar *v = var_of_expr(doc, obj);
    const JsNode *cls = NULL;
    bool statics = false;
    if (obj->type == JSN_ThisExpression) {
        cls = enclosing_class(doc, obj);
    } else if (v) {
        cls = class_of_var(v);
        statics = cls != NULL;
        // TypeScript: `x: Foo` -- the members of the file's class or interface Foo, or of a type literal.
        const JsNode *t = cls ? NULL : declared_type(v);
        if (t) {
            if (t->type == JSN_TSTypeLiteral) type_members(t, out);
            if (t->type == JSN_TSTypeReference && jn_typeName(t) && jn_typeName(t)->type == JSN_Identifier) {
                const JsRef *r = jslsp_id_ref(doc, jn_typeName(t));
                const JsVar *tv = r ? r->var : NULL;
                if (tv && tv->kind == JSV_CLASS && tv->decl) {
                    class_members(tv->decl, false, out);
                } else if (tv) {
                    for (size_t i = 0; i < tv->ids.len; i++) {
                        const JsNode *d = jslsp_parent(doc, tv->ids.items[i]);
                        if (d && d->type == JSN_TSInterfaceDeclaration) type_members(jn_body(d), out);
                        if (d && d->type == JSN_TSTypeAliasDeclaration && jn_typeAnnotation(d) &&
                            jn_typeAnnotation(d)->type == JSN_TSTypeLiteral)
                            type_members(jn_typeAnnotation(d), out);
                    }
                }
            }
        }
        if (!cls && v->init) {
            const JsNode *init = v->init;
            if (init->type == JSN_NewExpression) cls = class_of_var(var_of_expr(doc, jn_callee(init)));
            object_members(init, out);
        }
    }
    if (cls) class_members(cls, statics, out);
    // Assignments: same variable (or `this` inside the same class), then `.prototype.` ones.
    NodeList stack = ARRAY_INIT;
    JsNodePtrArray kids = ARRAY_INIT;
    if (doc->parse.program) array_push(&stack, doc->parse.program);
    while (stack.len) {
        const JsNode *n = array_pop(&stack);
        if (n->type == JSN_AssignmentExpression && jn_left(n) && jn_left(n)->type == JSN_MemberExpression &&
            !jn_has(jn_left(n), JS_FLAG_COMPUTED)) {
            const JsNode *lo = jn_object(jn_left(n));
            bool match = false;
            if (v && lo && var_of_expr(doc, lo) == v) match = true;
            if (!v && obj->type == JSN_Identifier && lo && lo->type == JSN_Identifier && sv_eq(lo->str, obj->str) &&
                !var_of_expr(doc, lo))
                match = true;
            if (obj->type == JSN_ThisExpression && lo && lo->type == JSN_ThisExpression &&
                enclosing_class(doc, lo) == cls && cls)
                match = true;
            // C.prototype.m = function ... for an instance of C
            if (lo && lo->type == JSN_MemberExpression && !jn_has(lo, JS_FLAG_COMPUTED) && jn_property(lo) &&
                sv_eq_cstr(jn_property(lo)->str, "prototype") && v && v->init &&
                v->init->type == JSN_NewExpression && jn_object(lo) && jn_callee(v->init) &&
                jn_object(lo)->type == JSN_Identifier && jn_callee(v->init)->type == JSN_Identifier &&
                sv_eq(jn_object(lo)->str, jn_callee(v->init)->str))
                match = true;
            if (match && jn_property(jn_left(n)))
                member_push(out, jn_property(jn_left(n))->str, jn_property(jn_left(n)), jn_right(n), n);
        }
        js_collect_children(n, &kids);
        for (size_t i = 0; i < kids.len; i++) array_push(&stack, (const JsNode *)kids.items[i]);
    }
    array_free(&kids);
    array_free(&stack);
}

static void append_jsdoc(Str *out, const JsLspDoc *doc, const JsNode *n) {
    Str jsdoc = jslsp_doc_comment_for(doc, n);
    if (jsdoc.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, V(&jsdoc));
    }
    str_free(&jsdoc);
}

static Str member_hover(const JsLspDoc *doc, const MemberDef *m) {
    Str head = STR_INIT;
    const JsNode *o = m->owner;
    if (o && (o->type == JSN_TSPropertySignature || o->type == JSN_TSMethodSignature ||
              o->type == JSN_TSAbstractPropertyDefinition || o->type == JSN_TSAbstractMethodDefinition ||
              (o->type == JSN_PropertyDefinition && jn_typeAnnotation(o)) ||
              (o->type == JSN_MethodDefinition && m->value &&
               m->value->type == JSN_TSEmptyBodyFunctionExpression))) {
        // TypeScript: the member as declared, `name?: T` / `m<T>(a: A): R`.
        const bool method = o->type == JSN_TSMethodSignature || o->type == JSN_TSAbstractMethodDefinition ||
                            o->type == JSN_MethodDefinition;
        Str text = one_line(slice(doc, o->start, o->end), 120);
        if (text.len && (text.ptr[text.len - 1] == ';' || text.ptr[text.len - 1] == ',')) str_truncate(&text, text.len - 1);
        str_append_cstr(&head, method ? "(method) " : "(property) ");
        str_append(&head, V(&text));
        str_free(&text);
    } else if (is_function(m->value)) {
        if (m->owner && m->owner->type == JSN_MethodDefinition) {
            str_append_cstr(&head, "(method) ");
            str_append(&head, V(&m->name));
            append_params_text(&head, doc, m->value);
        } else {
            append_function_head(&head, doc, m->value, V(&m->name));
        }
    } else if (m->value) {
        str_append_cstr(&head, "(property) ");
        str_append(&head, V(&m->name));
        str_append_cstr(&head, ": ");
        append_one_line(&head, slice(doc, m->value->start, m->value->end), 60);
    } else {
        str_append_cstr(&head, "(property) ");
        str_append(&head, V(&m->name));
    }
    Str out = str_from_cstr(fence(doc));
    str_append(&out, V(&head));
    str_append_cstr(&out, "\n```");
    str_free(&head);
    append_jsdoc(&out, doc, m->owner && m->owner->type != JSN_AssignmentExpression ? m->key : m->owner);
    return out;
}

static const char *kind_word(JsVarKind k) {
    switch (k) {
        case JSV_VAR:
            return "var";
        case JSV_LET:
            return "let";
        case JSV_CONST:
            return "const";
        case JSV_USING:
            return "using";
        default:
            return "";
    }
}

static void append_size(Str *out, size_t n) { str_appendf(out, "%zu", n); }
static void append_int(Str *out, int n) { str_appendf(out, "%d", n); }

// `type_note`: what the declaration files say the value is (`Circle`), "" for the file's own inference.
static Str var_hover(const JsLspDoc *doc, const JsVar *v, StrView type_note) {
    const StrView name = v->name;
    Str head = STR_INIT;
    const JsNode *id0 = v->ids.len ? v->ids.items[0] : NULL;
    switch (v->kind) {
        case JSV_FUNCTION:
        case JSV_FUNCTION_NAME:
            if (v->decl) {
                append_function_head(&head, doc, v->decl, name);
            } else {
                str_append_cstr(&head, "function ");
                str_append(&head, name);
            }
            break;
        case JSV_CLASS:
        case JSV_CLASS_NAME: {
            str_append_cstr(&head, v->decl && jn_has_ts(v->decl, JS_TS_ABSTRACT) ? "abstract class " : "class ");
            str_append(&head, name);
            append_type_params_text(&head, doc, v->decl);
            if (v->decl && jn_superClass(v->decl)) {
                str_append_cstr(&head, " extends ");
                append_one_line(&head, slice(doc, jn_superClass(v->decl)->start, jn_superClass(v->decl)->end), 40);
            }
            if (v->decl && jn_implements(v->decl).count) {
                const JsNodeList *im = &jn_implements(v->decl);
                str_append_cstr(&head, " implements ");
                append_one_line(&head, slice(doc, im->items[0]->start, im->items[im->count - 1]->end), 50);
            }
            break;
        }
        case JSV_PARAM: {
            const JsNode *id = id0;
            const JsNode *p = id ? jslsp_parent(doc, id) : NULL;
            const JsNode *pp = p && p->type == JSN_AssignmentPattern ? jslsp_parent(doc, p) : p;
            if (v->param_property && pp && pp->type == JSN_TSParameterProperty) {
                // `constructor(private readonly x: T)`
                str_append_cstr(&head, "(property) ");
                if (pp->accessibility.len) {
                    str_append(&head, pp->accessibility);
                    str_push(&head, ' ');
                }
                if (jn_has_ts(pp, JS_TS_READONLY)) str_append_cstr(&head, "readonly ");
                str_append(&head, name);
                append_annotation_text(&head, doc, id);
            } else {
                str_append_cstr(&head, "(parameter) ");
                str_append(&head, name);
                append_annotation_text(&head, doc, id);
            }
            if (p && p->type == JSN_AssignmentPattern && jn_left(p) == id && jn_right(p)) {
                str_append_cstr(&head, " = ");
                append_one_line(&head, slice(doc, jn_right(p)->start, jn_right(p)->end), 40);
            }
            break;
        }
        case JSV_CATCH_PARAM:
            str_append_cstr(&head, "(exception) ");
            str_append(&head, name);
            append_annotation_text(&head, doc, id0);
            break;
        case JSV_INTERFACE: {
            const JsNode *d = v->decl;
            const JsNode *body = d ? jn_body(d) : NULL;
            if (d && body) {
                append_one_line(&head, slice(doc, d->start, body->start), 100);
            } else {
                str_append_cstr(&head, "interface ");
                str_append(&head, name);
            }
            if (v->ids.len > 1) {
                str_append_cstr(&head, "  (+");
                append_size(&head, v->ids.len - 1);
                str_append_cstr(&head, " merged)");
            }
            break;
        }
        case JSV_TYPE_ALIAS:
            if (v->decl) {
                append_one_line(&head, slice(doc, v->decl->start, v->decl->end), 120);
            } else {
                str_append_cstr(&head, "type ");
                str_append(&head, name);
            }
            if (head.len && head.ptr[head.len - 1] == ';') str_truncate(&head, head.len - 1);
            break;
        case JSV_ENUM: {
            const JsNode *d = v->decl;
            if (d) {
                append_one_line(&head, slice(doc, d->start, d->end), 100);
            } else {
                str_append_cstr(&head, "enum ");
                str_append(&head, name);
            }
            break;
        }
        case JSV_ENUM_MEMBER: {
            const JsNode *body = v->decl ? jslsp_parent(doc, v->decl) : NULL;
            const JsNode *en = body && body->type != JSN_TSEnumDeclaration ? jslsp_parent(doc, body) : body;
            str_append_cstr(&head, "(enum member) ");
            if (en && jn_id(en)) {
                str_append(&head, jn_id(en)->str);
                str_push(&head, '.');
            }
            if (v->decl)
                append_one_line(&head, slice(doc, v->decl->start, v->decl->end), 60);
            else
                str_append(&head, name);
            break;
        }
        case JSV_NAMESPACE:
            str_append_cstr(&head, v->decl && sv_eq_cstr(v->decl->kind, "module") ? "module " : "namespace ");
            str_append(&head, name);
            break;
        case JSV_TYPE_PARAM: {
            const JsNode *d = v->decl;
            if (d && d->type == JSN_TSTypeParameter) {
                const JsNode *p = jslsp_parent(doc, d);
                str_append_cstr(&head, p && p->type == JSN_TSInferType ? "(type parameter, inferred) "
                                                                      : "(type parameter) ");
                append_one_line(&head, slice(doc, d->start, d->end), 80);
            } else {
                str_append_cstr(&head, "(type parameter) ");
                str_append(&head, name);
            }
            break;
        }
        case JSV_ARGUMENTS:
            str_append_cstr(&head, "arguments");
            break;
        case JSV_IMPORT: {
            const JsNode *spec = v->decl;
            if (spec && spec->type == JSN_TSImportEqualsDeclaration) {
                append_one_line(&head, slice(doc, spec->start, spec->end), 100);
                break;
            }
            const JsNode *decl = spec ? jslsp_parent(doc, spec) : NULL;
            const StrView src =
                decl && jn_source(decl) ? slice(doc, jn_source(decl)->start, jn_source(decl)->end) : sv_make(NULL, 0);
            if (decl && jn_has_ts(decl, JS_TS_TYPE_ONLY)) {
                if (spec->type == JSN_ImportDefaultSpecifier) {
                    str_append_cstr(&head, "import type ");
                    str_append(&head, name);
                } else if (spec->type == JSN_ImportNamespaceSpecifier) {
                    str_append_cstr(&head, "import type * as ");
                    str_append(&head, name);
                } else {
                    str_append_cstr(&head, "import type { ");
                    str_append(&head, slice(doc, spec->start, spec->end));
                    str_append_cstr(&head, " }");
                }
                str_append_cstr(&head, " from ");
                str_append(&head, src);
                break;
            }
            if (spec && spec->type == JSN_ImportDefaultSpecifier) {
                str_append_cstr(&head, "import ");
                str_append(&head, name);
            } else if (spec && spec->type == JSN_ImportNamespaceSpecifier) {
                str_append_cstr(&head, "import * as ");
                str_append(&head, name);
            } else {
                str_append_cstr(&head, "import { ");
                str_append(&head, spec ? slice(doc, spec->start, spec->end) : name);
                str_append_cstr(&head, " }");
            }
            str_append_cstr(&head, " from ");
            str_append(&head, src);
            break;
        }
        default: {
            if (v->ambient && v->decl) {
                const JsNode *vd = jslsp_parent(doc, v->decl);
                if (vd && jn_has_ts(vd, JS_TS_DECLARE)) str_append_cstr(&head, "declare ");
            }
            str_append_cstr(&head, kind_word(v->kind));
            str_push(&head, ' ');
            str_append(&head, name);
            append_annotation_text(&head, doc, id0);
            if (v->init) {
                if (is_function(v->init)) {
                    str_clear(&head);
                    str_append_cstr(&head, kind_word(v->kind));
                    str_push(&head, ' ');
                    str_append(&head, name);
                    str_append_cstr(&head, " = ");
                    append_function_head(&head, doc, v->init, sv_make(NULL, 0));
                } else {
                    str_append_cstr(&head, " = ");
                    append_one_line(&head, slice(doc, v->init->start, v->init->end), 70);
                }
            }
            break;
        }
    }
    Str out = str_from_cstr(fence(doc));
    str_append(&out, V(&head));
    str_append_cstr(&out, "\n```");
    str_free(&head);
    if (v->kind == JSV_ARGUMENTS) str_append_cstr(&out, "\n\nThe arguments the function was called with (array-like).");
    if (type_note.len) {
        str_append_cstr(&out, "\n\n*Type:* `");
        str_append(&out, type_note);
        str_append_cstr(&out, "`");
    } else if (v->init && !is_function(v->init) && v->init->type != JSN_Literal) {
        Str t = jslsp_infer_type(doc, v->init, 0);
        if (t.len && !sv_eq_cstr(V(&t), "Object") && !sv_eq_cstr(V(&t), "Function")) {
            str_append_cstr(&out, "\n\n*Type:* `");
            str_append(&out, V(&t));
            str_append_cstr(&out, "`");
        }
        str_free(&t);
    }
    if (v->ids.len) {
        const bool decl_doc = v->kind == JSV_FUNCTION || v->kind == JSV_CLASS || v->kind == JSV_INTERFACE ||
                              v->kind == JSV_TYPE_ALIAS || v->kind == JSV_ENUM || v->kind == JSV_NAMESPACE ||
                              v->kind == JSV_ENUM_MEMBER;
        append_jsdoc(&out, doc, decl_doc && v->decl ? v->decl : v->ids.items[0]);
        // A parameter's @param line from the function's JSDoc.
        if (v->kind == JSV_PARAM && v->decl) {
            Str fdoc = jslsp_doc_comment_for(doc, v->decl);
            Str tag = str_from_cstr("*@param* `");
            str_append(&tag, name);
            str_append_cstr(&tag, "`");
            const size_t at = sv_find(V(&fdoc), V(&tag), 0);
            if (at != SV_NPOS) {
                const size_t end = sv_find(V(&fdoc), C("\n\n"), at);
                str_append_cstr(&out, "\n\n");
                str_append(&out, sv_sub(V(&fdoc), at, end == SV_NPOS ? SV_NPOS : end - at));
            }
            str_free(&tag);
            str_free(&fdoc);
        }
    }
    int reads = 0, writes = 0;
    for (size_t i = 0; i < v->refs.len; i++) {
        if (v->refs.items[i]->read) reads++;
        if (v->refs.items[i]->write) writes++;
    }
    if (v->ids.len && v->kind != JSV_ARGUMENTS) {
        str_append_cstr(&out, "\n\n");
        append_int(&out, reads);
        str_append_cstr(&out, reads == 1 ? " read" : " reads");
        if (writes) {
            str_append_cstr(&out, ", ");
            append_int(&out, writes);
            str_append_cstr(&out, writes == 1 ? " write" : " writes");
        }
        if (v->exported) str_append_cstr(&out, " · exported");
    }
    return out;
}

static const char *const kKeywords[] = {
    "async",  "await",   "break",   "case",     "catch",  "class",      "const",  "continue", "debugger",
    "default", "delete", "do",      "else",     "export", "extends",    "false",  "finally",  "for",
    "function", "if",    "import",  "in",       "instanceof", "let",    "new",    "null",     "of",
    "return", "static",  "super",   "switch",   "this",   "throw",      "true",   "try",      "typeof",
    "undefined", "var",  "void",    "while",    "yield",
};

static JsLspItemKind completion_kind_of_api(const JsLspApi *a) {
    const StrView k = C(a->kind);
    if (sv_eq_cstr(k, "function")) return JS_LSP_KIND_FUNCTION;
    if (sv_eq_cstr(k, "method")) return JS_LSP_KIND_METHOD;
    if (sv_eq_cstr(k, "property")) return JS_LSP_KIND_PROPERTY;
    if (sv_eq_cstr(k, "class")) return JS_LSP_KIND_CLASS;
    if (sv_eq_cstr(k, "interface") || sv_eq_cstr(k, "type")) return JS_LSP_KIND_INTERFACE;
    if (sv_eq_cstr(k, "namespace")) return JS_LSP_KIND_MODULE;
    return JS_LSP_KIND_VARIABLE;
}

static JsLspItemKind completion_kind_of_var(const JsVar *v) {
    switch (v->kind) {
        case JSV_FUNCTION:
        case JSV_FUNCTION_NAME:
            return JS_LSP_KIND_FUNCTION;
        case JSV_CLASS:
        case JSV_CLASS_NAME:
            return JS_LSP_KIND_CLASS;
        case JSV_CONST:
            return v->init && is_function(v->init) ? JS_LSP_KIND_FUNCTION : JS_LSP_KIND_CONSTANT;
        case JSV_IMPORT:
            return JS_LSP_KIND_MODULE;
        default:
            return v->init && is_function(v->init) ? JS_LSP_KIND_FUNCTION : JS_LSP_KIND_VARIABLE;
    }
}

static StrView first_sig_line(const char *sig) {
    const StrView s = C(sig);
    const size_t nl = sv_find_char(s, '\n', 0);
    return nl == SV_NPOS ? s : sv_sub(s, 0, nl);
}

// The receiver chain text ending just before `dot` ("a.b.c", "this.x", "foo()"), walking back over
// names, dots and balanced brackets.
static uint32_t receiver_start(const char *t, uint32_t dot) {
    uint32_t i = dot;
    while (i > 0 && (t[i - 1] == ' ' || t[i - 1] == '\t')) i--;
    for (;;) {
        if (i == 0) return 0;
        const char c = t[i - 1];
        if (c == '\'' || c == '"' || c == '`') {
            uint32_t j = i - 1;
            while (j > 0 && !(t[j - 1] == c && (j < 2 || t[j - 2] != '\\'))) j--;
            return j > 0 ? j - 1 : i;
        }
        if (c == ')' || c == ']') {
            const char open = c == ')' ? '(' : '[';
            int depth = 0;
            uint32_t j = i;
            while (j > 0) {
                const char d = t[j - 1];
                if (d == c) depth++;
                if (d == open && --depth == 0) break;
                j--;
            }
            if (j == 0) return i;
            i = j - 1;
            // A call or index continues the chain leftwards (`a.b(1)[2]`); a bare bracket is a literal.
            if (i > 0 && (is_word_byte(t[i - 1]) || t[i - 1] == ')' || t[i - 1] == ']')) continue;
            if (i > 1 && t[i - 1] == '.' && t[i - 2] == '?') {
                i -= 2;
                continue;
            }
            return i;
        }
        if (is_word_byte(c)) {
            while (i > 0 && is_word_byte(t[i - 1])) i--;
            if (i > 0 && t[i - 1] == '.' && !(i > 1 && t[i - 2] == '.')) {
                i--;
                if (i > 0 && t[i - 1] == '?') i--;
                continue;
            }
            return i;
        }
        return i;
    }
}

// The node for a receiver: an expression in the tree ending exactly at `end` (the '.' position),
// starting at `start`.
static const JsNode *expr_at(const JsLspDoc *doc, uint32_t start, uint32_t end) {
    const JsNode *best = NULL;
    NodeList stack = ARRAY_INIT;
    JsNodePtrArray kids = ARRAY_INIT;
    if (doc->parse.program) array_push(&stack, doc->parse.program);
    while (stack.len) {
        const JsNode *n = array_pop(&stack);
        if (n->start > end || n->end < start) continue;
        if (n->start == start && n->end == end && n->type != JSN_ExpressionStatement) {
            if (!best) best = n;
        }
        js_collect_children(n, &kids);
        for (size_t i = 0; i < kids.len; i++) array_push(&stack, (const JsNode *)kids.items[i]);
    }
    array_free(&kids);
    array_free(&stack);
    return best;
}

static bool is_ts_type_node(int t) {
    const char *n = js_node_type_name(t);
    // TS* type nodes, not the TS declarations/expressions that hold values.
    if (strncmp(n, "TS", 2) != 0) return false;
    switch (t) {
        case JSN_TSAsExpression:
        case JSN_TSSatisfiesExpression:
        case JSN_TSNonNullExpression:
        case JSN_TSTypeAssertion:
        case JSN_TSInstantiationExpression:
        case JSN_TSEnumDeclaration:
        case JSN_TSEnumBody:
        case JSN_TSEnumMember:
        case JSN_TSModuleDeclaration:
        case JSN_TSModuleBlock:
        case JSN_TSDeclareFunction:
        case JSN_TSEmptyBodyFunctionExpression:
        case JSN_TSAbstractMethodDefinition:
        case JSN_TSAbstractPropertyDefinition:
        case JSN_TSAbstractAccessorProperty:
        case JSN_TSParameterProperty:
        case JSN_TSImportEqualsDeclaration:
        case JSN_TSExternalModuleReference:
        case JSN_TSExportAssignment:
        case JSN_TSNamespaceExportDeclaration:
        case JSN_TSTypeQuery:  // `typeof x`: x is a value
            return false;
        default:
            return true;
    }
}

static uint32_t skip_space_back(const char *t, uint32_t k) {
    while (k > 0 && (t[k - 1] == ' ' || t[k - 1] == '\t')) k--;
    return k;
}

static bool sv_is_one_of(StrView w, const char *const *list, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (sv_eq_cstr(w, list[i])) return true;
    }
    return false;
}

// Whether the word starting at `ps` is in a type: by the tree when the text parses there, else
// by what precedes it (`x: `, `): `, `as `, `satisfies `, `implements `, `keyof `, `Foo<`).
static bool in_type_position(const JsLspDoc *doc, uint32_t ps) {
    if (!doc->typescript) return false;
    {
        NodeList path = ARRAY_INIT;
        path_at(doc, ps, &path);
        int verdict = -1;
        for (size_t i = path.len; i-- > 0;) {
            const JsNode *n = path.items[i];
            if (n->type == JSN_Identifier || n->type == JSN_TSQualifiedName) continue;
            if (n->type == JSN_TSTypeQuery) {
                verdict = 0;
                break;
            }
            if (n->type == JSN_TSTypeAnnotation || n->type == JSN_TSTypeReference ||
                n->type == JSN_TSTypeParameterInstantiation || n->type == JSN_TSInterfaceHeritage ||
                n->type == JSN_TSClassImplements) {
                verdict = 1;
                break;
            }
            if (is_ts_type_node(n->type) && n->type != JSN_TSInterfaceBody && n->type != JSN_TSTypeLiteral &&
                n->type != JSN_TSTypeParameterDeclaration && n->type != JSN_TSTypeParameter) {
                verdict = 1;
                break;
            }
            break;
        }
        array_free(&path);
        if (verdict >= 0) return verdict == 1;
    }
    const char *t = str_cstr(&doc->text);
    const StrView tv = text_of(doc);
    uint32_t i = ps;
    i = skip_space_back(t, i);
    if (i == 0) return false;
    // The word before: `as`, `satisfies`, `implements`, `keyof`, `is`, `extends` (not a class's).
    {
        uint32_t w = i;
        while (w > 0 && is_word_byte(t[w - 1])) w--;
        const StrView word = sv_sub(tv, w, i - w);
        static const char *const kWords[] = {"as", "satisfies", "implements", "keyof", "is", "infer"};
        if (sv_is_one_of(word, kWords, 6)) return true;
        if (sv_eq_cstr(word, "extends")) {
            const size_t ls = rfind_char_at(tv, '\n', w);
            const StrView line = sv_sub(tv, ls == SV_NPOS ? 0 : ls + 1, w);
            return sv_find(line, C("class "), 0) == SV_NPOS;
        }
    }
    const char c = t[i - 1];
    if (c == '<') return i >= 2 && is_word_byte(t[i - 2]);  // Foo<|
    if (c == '|' || c == '&') {
        // `type U = A | |`
        const size_t ls = rfind_char_at(tv, '\n', i - 1);
        const StrView line = sv_sub(tv, ls == SV_NPOS ? 0 : ls + 1, i);
        return sv_find(line, C("type "), 0) != SV_NPOS || sv_find_char(line, ':', 0) != SV_NPOS;
    }
    if (c == '=') {
        // `type X<T> = |`
        const size_t ls = rfind_char_at(tv, '\n', i - 1);
        const size_t from = ls == SV_NPOS ? 0 : ls + 1;
        StrView line = sv_sub(tv, from, i - 1 - from);
        size_t k = 0;
        while (k < line.len && (line.ptr[k] == ' ' || line.ptr[k] == '\t')) k++;
        if (k == line.len) return false;
        line = sv_tail(line, k);
        if (sv_starts_with(line, C("export "))) line = sv_tail(line, 7);
        if (sv_starts_with(line, C("declare "))) line = sv_tail(line, 8);
        return sv_starts_with(line, C("type "));
    }
    if (c != ':') return false;
    // `name: |`, `name?: |`, `): |`
    uint32_t j = skip_space_back(t, i - 1);
    if (j > 0 && t[j - 1] == ')') return true;
    if (j > 0 && t[j - 1] == '?') j--;
    uint32_t w = j;
    while (w > 0 && is_word_byte(t[w - 1])) w--;
    if (w == j) return false;
    const uint32_t before = skip_space_back(t, w);
    {
        uint32_t w2 = before;
        while (w2 > 0 && is_word_byte(t[w2 - 1])) w2--;
        const StrView word = sv_sub(tv, w2, before - w2);
        static const char *const kMods[] = {"let",       "const",  "var",     "readonly", "private",
                                            "public",    "protected", "static", "declare", "accessor"};
        if (sv_is_one_of(word, kMods, 10)) return true;
    }
    // Inside which bracket? `(`: a parameter; `{`: a class body or a type, not an object literal.
    int depth = 0;
    for (uint32_t k = w; k > 0; k--) {
        const char d = t[k - 1];
        if (d == ')' || d == ']' || d == '}') depth++;
        if (d == '(' || d == '[' || d == '{') {
            if (depth > 0) {
                depth--;
                continue;
            }
            if (d == '(') return sv_find_char(tv, '?', k) > w;  // not a ternary's `:`
            if (d == '[') return false;
            // `{`: what holds it?
            NodeList p2 = ARRAY_INIT;
            path_at(doc, k, &p2);
            bool r = false;
            for (size_t q = p2.len; q-- > 0;) {
                const int ty = p2.items[q]->type;
                if (ty == JSN_ClassBody || ty == JSN_TSInterfaceBody || ty == JSN_TSTypeLiteral) {
                    r = true;
                    break;
                }
                if (ty == JSN_ObjectExpression || ty == JSN_BlockStatement || ty == JSN_ObjectPattern) break;
            }
            array_free(&p2);
            return r;
        }
    }
    return false;
}

// ---- declaration files (js_lsp_dts.h) ----
//
// Just enough inference for a module a declaration file types: `require("x")` and `import`
// give its exports, `new C(...)` an instance of the class, a call what its (first) signature
// declares it returns, `.p` the declared type of a property. A variable takes the value of its
// initializer, or of the module it destructures; nothing else is tracked (parameters,
// reassignments and loops stay unknown).

typedef enum DtsValKind {
    DV_NONE,
    DV_NAMESPACE,
    DV_CLASS,
    DV_INSTANCE,
    DV_FUNCTION,
    DV_ENUM,
    DV_ENUM_MEMBER,
    DV_METHOD,
    DV_PROPERTY,
    DV_VARIABLE
} DtsValKind;

typedef struct DtsVal {
    DtsValKind k;
    const JsDtsModule *mod;
    const JsDtsScope *scope;    // Namespace: whose exports
    const JsDtsDecl *decl;      // the declaration; Method / Property / EnumMember: the owner
    const JsDtsMember *member;  // Method / Property / EnumMember
    const JsDtsDecl *self;      // Method / Property: the instance's class (what `this` returns)
} DtsVal;

static DtsVal dts_none(void) {
    DtsVal v;
    memset(&v, 0, sizeof v);
    return v;
}

static DtsVal decl_val(const JsDtsModule *m, const JsDtsDecl *d) {
    DtsVal v = dts_none();
    if (!m || !d) return v;
    v.mod = m;
    v.decl = d;
    switch (d->kind) {
        case JS_DTS_FUNCTION:
            v.k = DV_FUNCTION;
            break;
        case JS_DTS_CLASS:
            v.k = DV_CLASS;
            break;
        case JS_DTS_ENUM:
            v.k = DV_ENUM;
            break;
        case JS_DTS_VARIABLE:
            v.k = DV_VARIABLE;
            break;
        case JS_DTS_NAMESPACE:
            v.k = DV_NAMESPACE;
            v.scope = d->ns;
            break;
        default:  // an interface or a type alias: no value
            return dts_none();
    }
    return v;
}

// A value of the declared type `type` (written in `scope`): an instance of the class it names.
static DtsVal value_of_type(const JsDtsModule *m, const JsDtsScope *scope, StrView type, const JsDtsDecl *self) {
    DtsVal v = dts_none();
    if (!m) return v;
    StrView t = type;
    while (t.len && t.ptr[t.len - 1] == ' ') t.len--;
    if (sv_eq_cstr(t, "this") && self) {
        v.k = DV_INSTANCE;
        v.mod = m;
        v.decl = self;
        return v;
    }
    if (sv_starts_with(t, C("typeof "))) return decl_val(m, scope ? js_dts_scope_find(scope, sv_tail(t, 7)) : NULL);
    const JsDtsDecl *c = js_dts_class_of_type(m, scope, t);
    if (c) {
        v.k = DV_INSTANCE;
        v.mod = m;
        v.decl = c;
    }
    return v;
}

// A variable or property stands for a value of its declared type.
static DtsVal resolved(DtsVal v) {
    if (v.k == DV_VARIABLE) return value_of_type(v.mod, v.decl->scope, V(&v.decl->type), NULL);
    if (v.k == DV_PROPERTY) return value_of_type(v.mod, v.decl->scope, V(&v.member->type), v.self);
    return v;
}

// What `import`/`require` of `spec` gives: its exports, or what `export =` names (`deflt`: the
// default import, which is the whole module for one with no default export, as node gives a
// CommonJS module).
static DtsVal module_val(const JsLspDoc *doc, StrView spec, bool deflt) {
    DtsVal v = dts_none();
    const JsDtsModule *m = jslsp_dts_module(doc, spec);
    if (!m) return v;
    const JsDtsScope *sc = &m->root;
    JsDtsScope **amb = (JsDtsScope **)strmap_get(&m->ambient, spec);
    if (amb) sc = *amb;
    if (deflt) {
        const JsDtsDecl *d = js_dts_scope_export(sc, C("default"));
        if (d) return decl_val(m, d);
    }
    const JsDtsDecl *eq = js_dts_scope_export_equals(sc);
    if (eq) {
        const DtsVal e = decl_val(m, eq);
        if (e.k != DV_NONE) return e;
    }
    v.k = DV_NAMESPACE;
    v.mod = m;
    v.scope = sc;
    return v;
}

static DtsVal dts_from_ns(const JsDtsModule *m, const JsDtsDecl *d, StrView name) {
    return d && d->ns ? decl_val(m, js_dts_scope_export(d->ns, name)) : dts_none();
}

static DtsVal dts_member(const JsDtsModule *m, const JsDtsDecl *cls, bool statics, StrView name) {
    const JsDtsDecl *owner = NULL;
    const JsDtsMember *mm = js_dts_member(m, cls, name, statics, &owner);
    DtsVal r = dts_none();
    if (!mm) return r;
    r.k = mm->kind == JS_DTS_METHOD ? DV_METHOD : DV_PROPERTY;
    r.mod = m;
    r.decl = owner;
    r.member = mm;
    r.self = statics ? NULL : cls;
    return r;
}

static DtsVal member_of(DtsVal base0, StrView name) {
    const DtsVal base = resolved(base0);
    DtsVal v = dts_none();
    if (base.k == DV_NONE || name.len == 0) return v;
    const JsDtsModule *m = base.mod;
    switch (base.k) {
        case DV_NAMESPACE:
            return decl_val(m, base.scope ? js_dts_scope_export(base.scope, name) : NULL);
        case DV_CLASS:
            v = dts_member(m, base.decl, true, name);
            return v.k != DV_NONE ? v : dts_from_ns(m, base.decl, name);
        case DV_INSTANCE:
            return dts_member(m, base.decl, false, name);
        case DV_FUNCTION:
            return dts_from_ns(m, base.decl, name);
        case DV_ENUM:
            for (size_t i = 0; i < base.decl->members.len; i++) {
                const JsDtsMember *mm = &base.decl->members.items[i];
                if (mm->kind != JS_DTS_ENUM_MEMBER || !sv_eq(V(&mm->name), name)) continue;
                v.k = DV_ENUM_MEMBER;
                v.mod = m;
                v.decl = base.decl;
                v.member = mm;
                return v;
            }
            return dts_from_ns(m, base.decl, name);
        default:
            return v;
    }
}

// What calling (`new`: constructing) a value gives.
static DtsVal call_of(DtsVal callee0, bool is_new) {
    const DtsVal callee = resolved(callee0);
    DtsVal v = dts_none();
    if (is_new) {
        if (callee.k != DV_CLASS) return v;
        v.k = DV_INSTANCE;
        v.mod = callee.mod;
        v.decl = callee.decl;
        return v;
    }
    if (callee.k == DV_FUNCTION && callee.decl->sigs.len)
        return value_of_type(callee.mod, callee.decl->scope, V(&callee.decl->sigs.items[0].ret), NULL);
    if (callee.k == DV_METHOD && callee.member->sigs.len)
        return value_of_type(callee.mod, callee.decl->scope, V(&callee.member->sigs.items[0].ret), callee.self);
    return v;
}

static DtsVal expr_val(const JsLspDoc *doc, const JsNode *e, int depth);

static StrView key_name(const JsNode *k) {
    if (!k) return sv_make(NULL, 0);
    if (k->type == JSN_Identifier) return k->str;
    if (k->type == JSN_Literal && k->lit == JS_LIT_STRING) return k->str2;
    return sv_make(NULL, 0);
}

static StrView string_literal(const JsNode *n) {
    return n && n->type == JSN_Literal && n->lit == JS_LIT_STRING ? n->str2 : sv_make(NULL, 0);
}

static DtsVal var_val(const JsLspDoc *doc, const JsVar *var, int depth) {
    if (!var || depth > 32) return dts_none();
    if (var->kind == JSV_IMPORT && var->decl) {
        const JsNode *spec = var->decl;
        if (spec->type == JSN_TSImportEqualsDeclaration) {
            // import x = require("y")
            const JsNode *ref = jn_moduleReference(spec);
            if (ref && ref->type == JSN_TSExternalModuleReference) {
                const StrView s = string_literal(jn_expression(ref));
                if (s.len) return module_val(doc, s, false);
            }
            return dts_none();
        }
        const JsNode *decl = jslsp_parent(doc, spec);
        const StrView src =
            decl && decl->type == JSN_ImportDeclaration ? string_literal(jn_source(decl)) : sv_make(NULL, 0);
        if (src.len == 0) return dts_none();
        if (spec->type == JSN_ImportNamespaceSpecifier) return module_val(doc, src, false);
        if (spec->type == JSN_ImportDefaultSpecifier) return module_val(doc, src, true);
        const StrView name = key_name(jn_imported(spec));
        if (sv_eq_cstr(name, "default")) return module_val(doc, src, true);
        return member_of(module_val(doc, src, false), name);
    }
    if (var->kind != JSV_CONST && var->kind != JSV_LET && var->kind != JSV_VAR) return dts_none();
    if (var->in_pattern && var->ids.len && var->decl && var->decl->type == JSN_VariableDeclarator) {
        // const { Circle, add: plus } = require("x"): the source's member of the key's name.
        const JsNode *id = var->ids.items[0];
        const JsNode *p = jslsp_parent(doc, id);
        if (p && p->type == JSN_AssignmentPattern) p = jslsp_parent(doc, p);
        const JsNode *pat = p ? jslsp_parent(doc, p) : NULL;
        if (!p || p->type != JSN_Property || jn_has(p, JS_FLAG_COMPUTED) || pat != jn_id(var->decl))
            return dts_none();
        return member_of(expr_val(doc, jn_init(var->decl), depth + 1), key_name(jn_key(p)));
    }
    return expr_val(doc, var->init, depth + 1);
}

static DtsVal expr_val(const JsLspDoc *doc, const JsNode *e, int depth) {
    if (!e || depth > 32) return dts_none();
    switch (e->type) {
        case JSN_Identifier:
            return var_val(doc, var_of_expr(doc, e), depth + 1);
        case JSN_ParenthesizedExpression:
        case JSN_ChainExpression:
        case JSN_TSNonNullExpression:
        case JSN_TSAsExpression:
        case JSN_TSSatisfiesExpression:
            return expr_val(doc, jn_expression(e), depth + 1);
        case JSN_CallExpression: {
            const JsNode *c = jn_callee(e);
            if (c && c->type == JSN_Identifier && sv_eq_cstr(c->str, "require") && !var_of_expr(doc, c) &&
                jn_arguments(e).count == 1) {
                const StrView s = string_literal(jn_arguments(e).items[0]);
                return s.len == 0 ? dts_none() : module_val(doc, s, false);
            }
            return call_of(expr_val(doc, c, depth + 1), false);
        }
        case JSN_NewExpression:
            return call_of(expr_val(doc, jn_callee(e), depth + 1), true);
        case JSN_MemberExpression: {
            const StrView name =
                jn_has(e, JS_FLAG_COMPUTED) ? string_literal(jn_property(e)) : key_name(jn_property(e));
            return member_of(expr_val(doc, jn_object(e), depth + 1), name);
        }
        default:
            return dts_none();
    }
}

typedef ARRAY(bool) BoolArray;

// A receiver written as text (`dm`, `dm.Circle.unit()`, `v.set_x(1)`, `require("x")`), when a
// half-typed line kept it out of the tree: the root by the scope at `off`, then member by member.
// `is_new`: the text follows `new`, which applies to its first call (`new dm.Vec2(1, 2).`).
static DtsVal dts_val_of_text(const JsLspDoc *doc, uint32_t off, StrView recv, bool is_new) {
    StrList parts = STRLIST_INIT, args = STRLIST_INIT;
    BoolArray called = ARRAY_INIT;
    DtsVal v = dts_none();
    strlist_push(&parts, sv_make(NULL, 0));
    strlist_push(&args, sv_make(NULL, 0));
    array_push(&called, false);
    for (size_t i = 0; i < recv.len; i++) {
        const char ch = recv.ptr[i];
        if (ch == '(' || ch == '[') {
            const char close = ch == '(' ? ')' : ']';
            int depth = 0;
            const size_t from = i;
            for (; i < recv.len; i++) {
                if (recv.ptr[i] == ch) depth++;
                if (recv.ptr[i] == close && --depth == 0) break;
            }
            if (ch == '[') goto done;  // an index: unknown
            array_last(&called) = true;
            str_set(&array_last(&args), sv_sub(recv, from + 1, i > from ? i - from - 1 : 0));
            continue;
        }
        if (ch == '?') continue;
        if (ch == '.') {
            strlist_push(&parts, sv_make(NULL, 0));
            strlist_push(&args, sv_make(NULL, 0));
            array_push(&called, false);
            continue;
        }
        if (ch == ' ' || ch == '\t' || ch == '\n') continue;
        str_push(&array_last(&parts), ch);
    }
    {
        const StrView root = V(&parts.items[0]);
        if (!jslsp_is_identifier_name(root)) goto done;
        const JsVar *var = NULL;
        for (const JsScope *s = jslsp_scope_at(doc, off); s && !var; s = s->parent) var = jslsp_scope_find(s, root);
        if (!var && sv_eq_cstr(root, "require") && called.items[0]) {
            StrView a = V(&args.items[0]);
            while (a.len && (a.ptr[a.len - 1] == ' ' || a.ptr[a.len - 1] == ',')) a.len--;
            while (a.len && a.ptr[0] == ' ') a = sv_tail(a, 1);
            if (a.len < 2 || (a.ptr[0] != '"' && a.ptr[0] != '\'') || a.ptr[a.len - 1] != a.ptr[0]) goto done;
            v = module_val(doc, sv_sub(a, 1, a.len - 2), false);
        } else {
            v = var_val(doc, var, 0);
            if (called.items[0]) {
                v = call_of(v, is_new);
                is_new = false;
            }
        }
        for (size_t k = 1; k < parts.len && v.k != DV_NONE; k++) {
            v = member_of(v, V(&parts.items[k]));
            if (called.items[k]) {
                v = call_of(v, is_new);
                is_new = false;
            }
        }
        if (is_new) v = dts_none();  // `new dm.Circle.` is not an instance of anything
    }
done:
    strlist_free(&parts);
    strlist_free(&args);
    array_free(&called);
    return v;
}

static Str dts_hover(DtsVal v) {
    Str out = STR_INIT;
    switch (v.k) {
        case DV_NAMESPACE:
            if (v.decl) {
                js_dts_decl_hover(&out, v.mod, v.decl);
                break;
            }
            str_append_cstr(&out, "```ts\nmodule\n```\n\n");
            js_dts_module_note(&out, v.mod, v.scope);
            break;
        case DV_CLASS:
        case DV_INSTANCE:
        case DV_FUNCTION:
        case DV_ENUM:
        case DV_VARIABLE:
            js_dts_decl_hover(&out, v.mod, v.decl);
            break;
        case DV_METHOD:
        case DV_PROPERTY:
        case DV_ENUM_MEMBER:
            js_dts_member_hover(&out, v.mod, v.decl, v.member);
            break;
        default:
            break;
    }
    return out;
}

// ---- completion sink ----

typedef struct Completion {
    JsLspItemArray *out;
    StrMap seen;
    StrView prefix;
    int pc, col;
} Completion;

static void add_item(Completion *cp, StrView label, JsLspItemKind kind, StrView detail, StrView docs) {
    if (label.len == 0) return;
    bool added = false;
    strmap_put(&cp->seen, label, &added);
    if (!added) return;
    if (cp->prefix.len) {
        // Prefix match, case-insensitively; the client narrows further.
        if (label.len < cp->prefix.len) return;
        for (size_t i = 0; i < cp->prefix.len; i++) {
            if (tolower((unsigned char)label.ptr[i]) != tolower((unsigned char)cp->prefix.ptr[i])) return;
        }
    }
    JsLspItem it;
    it.label = str_from(label);
    it.insert_text = str_from(label);
    it.kind = kind;
    it.detail = str_from(detail);
    it.documentation = str_from(docs);
    it.replace_start = cp->pc;
    it.replace_end = cp->col;
    array_push(cp->out, it);
}

static JsLspItemKind dts_decl_kind(const JsDtsDecl *d) {
    switch (d->kind) {
        case JS_DTS_FUNCTION:
            return JS_LSP_KIND_FUNCTION;
        case JS_DTS_CLASS:
            return JS_LSP_KIND_CLASS;
        case JS_DTS_ENUM:
            return JS_LSP_KIND_ENUM;
        case JS_DTS_NAMESPACE:
            return JS_LSP_KIND_MODULE;
        case JS_DTS_VARIABLE:
            return sv_eq_cstr(V(&d->var_kind), "const") ? JS_LSP_KIND_CONSTANT : JS_LSP_KIND_VARIABLE;
        default:
            return JS_LSP_KIND_INTERFACE;
    }
}

static Str dts_decl_detail(const JsDtsDecl *d) {
    Str out = STR_INIT;
    switch (d->kind) {
        case JS_DTS_FUNCTION:
            if (d->sigs.len == 0)
                str_append_cstr(&out, "function");
            else
                js_dts_signature_label(&out, &d->sigs.items[0], V(&d->name));
            break;
        case JS_DTS_CLASS:
            str_append_cstr(&out, d->abstract_ ? "abstract class " : "class ");
            str_append(&out, V(&d->name));
            if (d->bases.len) {
                str_append_cstr(&out, " extends ");
                str_append(&out, V(&d->bases.items[0]));
            }
            break;
        case JS_DTS_ENUM:
            str_append_cstr(&out, "enum ");
            str_append(&out, V(&d->name));
            break;
        case JS_DTS_NAMESPACE:
            str_append_cstr(&out, "namespace ");
            str_append(&out, V(&d->name));
            break;
        case JS_DTS_VARIABLE:
            str_append(&out, V(&d->type));
            break;
        default:
            break;
    }
    return out;
}

static void dts_add_exports(Completion *cp, const JsDtsScope *sc) {
    if (!sc) return;
    JsDtsExportArray ex = ARRAY_INIT;
    js_dts_scope_exports(sc, &ex);
    for (size_t i = 0; i < ex.len; i++) {
        const JsDtsDecl *d = ex.items[i].decl;
        if (d->kind == JS_DTS_INTERFACE || d->kind == JS_DTS_TYPE_ALIAS) continue;  // types only
        Str detail = dts_decl_detail(d);
        add_item(cp, ex.items[i].name, dts_decl_kind(d), V(&detail), V(&d->doc));
        str_free(&detail);
    }
    array_free(&ex);
}

static void dts_add_members(Completion *cp, const JsDtsModule *mod, const JsDtsDecl *cls, bool statics) {
    JsDtsOwnedMemberArray ms = ARRAY_INIT;
    js_dts_members(mod, cls, statics, &ms);
    for (size_t i = 0; i < ms.len; i++) {
        const JsDtsMember *mm = ms.items[i].member;
        if (mm->kind == JS_DTS_METHOD) {
            StrView docs = sv_make(NULL, 0);
            for (size_t k = 0; k < mm->sigs.len; k++) {
                if (docs.len == 0) docs = V(&mm->sigs.items[k].doc);
            }
            Str label = STR_INIT;
            if (mm->sigs.len) js_dts_signature_label(&label, &mm->sigs.items[0], V(&mm->name));
            add_item(cp, V(&mm->name), JS_LSP_KIND_METHOD, V(&label), docs);
            str_free(&label);
        } else {
            add_item(cp, V(&mm->name), JS_LSP_KIND_PROPERTY, V(&mm->type), V(&mm->doc));
        }
    }
    array_free(&ms);
}

// The members a value has by its declarations, for completion after `.`.
static void dts_members(DtsVal v0, Completion *cp) {
    const DtsVal v = resolved(v0);
    switch (v.k) {
        case DV_NAMESPACE:
            dts_add_exports(cp, v.scope);
            break;
        case DV_CLASS:
            dts_add_members(cp, v.mod, v.decl, true);
            if (v.decl->ns) dts_add_exports(cp, v.decl->ns);
            break;
        case DV_INSTANCE:
            dts_add_members(cp, v.mod, v.decl, false);
            break;
        case DV_FUNCTION:
            if (v.decl->ns) dts_add_exports(cp, v.decl->ns);
            break;
        case DV_ENUM:
            for (size_t i = 0; i < v.decl->members.len; i++) {
                const JsDtsMember *mm = &v.decl->members.items[i];
                add_item(cp, V(&mm->name), JS_LSP_KIND_ENUM_MEMBER, V(&mm->type), V(&mm->doc));
            }
            if (v.decl->ns) dts_add_exports(cp, v.decl->ns);
            break;
        default:
            break;
    }
}

// ---- hover -----------------------------------------------------------------------------------------------------

void js_lsp_hover_init(JsLspHoverResult *h) { memset(h, 0, sizeof *h); }

void js_lsp_hover_free(JsLspHoverResult *h) {
    str_free(&h->text);
    memset(h, 0, sizeof *h);
}

static void set_take(Str *dst, Str *src) {
    str_free(dst);
    *dst = *src;
    str_init(src);
}

void js_lsp_hover(const JsLspDoc *doc, int line, int col, JsLspHoverResult *info) {
    const uint32_t off = jslsp_off(doc, line, col);
    const JsHit *h = jslsp_hit_at(doc, off);
    if (!h) return;
    info->range = jslsp_range(doc, h->start, h->end);
    if (h->var) {
        info->found = true;
        // A value a declaration file types: what it declares, with the file's own view.
        const DtsVal dv = var_val(doc, h->var, 0);
        Str text = STR_INIT;
        if (dv.k == DV_NONE) {
            text = var_hover(doc, h->var, sv_make(NULL, 0));
        } else if (dv.k == DV_NAMESPACE && !dv.decl) {
            text = var_hover(doc, h->var, sv_make(NULL, 0));
            str_append_cstr(&text, "\n\n");
            js_dts_module_note(&text, dv.mod, dv.scope);
        } else if (dv.k == DV_INSTANCE) {
            text = var_hover(doc, h->var, V(&dv.decl->name));
        } else if (h->var->kind == JSV_IMPORT || h->var->in_pattern) {
            text = dts_hover(dv);  // `import { add }`, `const { add } = require(...)`: the declaration itself
        } else {
            text = var_hover(doc, h->var, sv_make(NULL, 0));
            str_append_cstr(&text, "\n\n---\n\n");
            Str d = dts_hover(dv);
            str_append(&text, V(&d));
            str_free(&d);
        }
        set_take(&info->text, &text);
        return;
    }
    if (h->ref) {
        const StrView name = h->node->str;
        const JsLspApi *a = jslsp_find_api(name);
        Str text = STR_INIT;
        if (a) {
            text = api_hover(a);
        } else {
            str_append_cstr(&text, fence(doc));
            str_append_cstr(&text, "(global) ");
            str_append(&text, name);
            str_append_cstr(&text, jslsp_is_host_global(name) ? "\n```" : "\n```\n\nNot declared in this file.");
        }
        info->found = true;
        set_take(&info->text, &text);
        return;
    }
    if (h->label) {
        info->found = true;
        Str text = str_from_cstr(fence(doc));
        str_append_cstr(&text, "(label) ");
        str_append(&text, h->node->str);
        str_append_cstr(&text, "\n```");
        set_take(&info->text, &text);
        return;
    }
    if (h->member) {
        const JsNode *p = jslsp_parent(doc, h->node);
        const StrView name = h->node->str;
        if (p && p->type == JSN_MemberExpression && jn_property(p) == h->node) {
            MemberDefArray ms = ARRAY_INIT;
            file_members(doc, jn_object(p), &ms);
            for (size_t i = 0; i < ms.len; i++) {
                if (sv_eq(V(&ms.items[i].name), name)) {
                    info->found = true;
                    Str text = member_hover(doc, &ms.items[i]);
                    set_take(&info->text, &text);
                    members_free(&ms);
                    return;
                }
            }
            members_free(&ms);
            const DtsVal dv = member_of(expr_val(doc, jn_object(p), 0), name);
            if (dv.k != DV_NONE) {
                info->found = true;
                Str text = dts_hover(dv);
                set_take(&info->text, &text);
                return;
            }
            StrList owners = STRLIST_INIT;
            owners_of(doc, jn_object(p), &owners);
            const JsLspApi *a = owners.len == 0 ? guess_member_api(name) : find_in_owners(&owners, name);
            strlist_free(&owners);
            if (a) {
                info->found = true;
                Str text = api_hover(a);
                set_take(&info->text, &text);
            }
            return;
        }
        // `const { Circle: C } = require("x")`: the key is the module's export.
        if (p && p->type == JSN_Property && !jn_has(p, JS_FLAG_COMPUTED) && jn_key(p) == h->node) {
            const JsNode *pat = jslsp_parent(doc, p);
            const JsNode *vd = pat && pat->type == JSN_ObjectPattern ? jslsp_parent(doc, pat) : NULL;
            if (vd && vd->type == JSN_VariableDeclarator && jn_id(vd) == pat) {
                const DtsVal dv = member_of(expr_val(doc, jn_init(vd), 0), name);
                if (dv.k != DV_NONE) {
                    info->found = true;
                    Str text = dts_hover(dv);
                    set_take(&info->text, &text);
                    return;
                }
            }
        }
        if (p && (p->type == JSN_Property || p->type == JSN_MethodDefinition || p->type == JSN_PropertyDefinition ||
                  p->type == JSN_TSAbstractMethodDefinition || p->type == JSN_TSAbstractPropertyDefinition ||
                  p->type == JSN_AccessorProperty || p->type == JSN_TSPropertySignature ||
                  p->type == JSN_TSMethodSignature)) {
            MemberDef m;
            m.name = str_from(name);
            m.key = h->node;
            m.value = jn_value(p);
            m.owner = p;
            info->found = true;
            Str text = member_hover(doc, &m);
            set_take(&info->text, &text);
            str_free(&m.name);
        }
    }
}

// ---- completion ------------------------------------------------------------------------------------------------

void js_lsp_items_free(JsLspItemArray *a) {
    for (size_t i = 0; i < a->len; i++) {
        JsLspItem *it = &a->items[i];
        str_free(&it->label);
        str_free(&it->insert_text);
        str_free(&it->detail);
        str_free(&it->documentation);
    }
    array_free(a);
}

static const JsScope *scope_lookup(const JsLspDoc *doc, uint32_t off, StrView name, const JsVar **out) {
    const JsVar *v = NULL;
    const JsScope *s = jslsp_scope_at(doc, off);
    for (; s && !v; s = s->parent) v = jslsp_scope_find(s, name);
    *out = v;
    return s;
}

static void move_members(MemberDefArray *dst, MemberDefArray *src) {
    members_free(dst);
    *dst = *src;
    src->items = NULL;
    src->len = src->cap = 0;
}

// The members after a dot whose receiver kept out of the tree: by the text (see js_lsp_completions).
static void members_by_text(const JsLspDoc *doc, uint32_t off, StrView recv, MemberDefArray *mems, StrList *owners) {
    const char c0 = recv.ptr[0];
    if (sv_eq_cstr(recv, "this")) {
        const JsNode *cls = NULL;
        NodeList stack = ARRAY_INIT;
        JsNodePtrArray kids = ARRAY_INIT;
        if (doc->parse.program) array_push(&stack, doc->parse.program);
        while (stack.len) {
            const JsNode *n = array_pop(&stack);
            if (!(n->start <= off && off <= n->end)) continue;
            if (n->type == JSN_ClassDeclaration || n->type == JSN_ClassExpression) cls = n;
            js_collect_children(n, &kids);
            for (size_t i = 0; i < kids.len; i++) array_push(&stack, (const JsNode *)kids.items[i]);
        }
        if (cls) {
            // A `this` inside the class gathers its members and `this.x =` assignments.
            const JsNode *any_this = NULL;
            array_clear(&stack);
            array_push(&stack, cls);
            while (stack.len && !any_this) {
                const JsNode *n = array_pop(&stack);
                if (n->type == JSN_ThisExpression && enclosing_class(doc, n) == cls) any_this = n;
                js_collect_children(n, &kids);
                for (size_t i = 0; i < kids.len; i++) array_push(&stack, (const JsNode *)kids.items[i]);
            }
            if (any_this) {
                MemberDefArray m2 = ARRAY_INIT;
                file_members(doc, any_this, &m2);
                move_members(mems, &m2);
            } else {
                class_members(cls, false, mems);
            }
        }
        array_free(&kids);
        array_free(&stack);
    } else if (c0 == '\'' || c0 == '"' || c0 == '`') {
        strlist_free(owners);
        owners_of_type(C("String"), owners);
    } else if (c0 == '[') {
        strlist_free(owners);
        owners_of_type(C("Array"), owners);
    } else if (isdigit((unsigned char)c0)) {
        strlist_free(owners);
        owners_of_type(C("Number"), owners);
    } else {
        // a, a.b, a.b(), a?.b: the root by scope, then each member by its declared type.
        StrList parts = STRLIST_INIT;
        BoolArray called = ARRAY_INIT;
        {
            size_t i = 0;
            Str cur = STR_INIT;
            bool call = false;
            while (i < recv.len) {
                const char ch = recv.ptr[i];
                if (ch == '(' || ch == '[') {
                    const char close = ch == '(' ? ')' : ']';
                    int depth = 0;
                    for (; i < recv.len; i++) {
                        if (recv.ptr[i] == ch) depth++;
                        if (recv.ptr[i] == close && --depth == 0) break;
                    }
                    if (ch == '(')
                        call = true;
                    else
                        str_append_cstr(&cur, "[]");
                    i++;
                    continue;
                }
                if (ch == '.' || ch == '?') {
                    if (ch == '.') {
                        strlist_push(&parts, V(&cur));
                        array_push(&called, call);
                        str_clear(&cur);
                        call = false;
                    }
                    i++;
                    continue;
                }
                str_push(&cur, ch);
                i++;
            }
            strlist_push(&parts, V(&cur));
            array_push(&called, call);
            str_free(&cur);
        }
        const StrView root = V(&parts.items[0]);
        if (jslsp_is_identifier_name(root)) {
            const JsVar *v = NULL;
            scope_lookup(doc, off, root, &v);
            if (called.items[0]) {
                const JsLspApi *a = v ? NULL : jslsp_find_api(root);
                if (a) {
                    Str rt = jslsp_return_type_of(C(a->signature));
                    strlist_free(owners);
                    owners_of_type(V(&rt), owners);
                    str_free(&rt);
                }
            } else if (v && v->refs.len) {
                MemberDefArray m2 = ARRAY_INIT;
                file_members(doc, v->refs.items[0]->id, &m2);
                move_members(mems, &m2);
                strlist_free(owners);
                owners_of(doc, v->refs.items[0]->id, owners);
            } else if (v && v->ids.len && jn_typeAnnotation(v->ids.items[0])) {
                // TypeScript: a declared type (`m: Map<K, V>`, `p: Point`).
                MemberDefArray m2 = ARRAY_INIT;
                file_members(doc, v->ids.items[0], &m2);
                move_members(mems, &m2);
                strlist_free(owners);
                owners_of(doc, v->ids.items[0], owners);
            } else if (v) {
                const JsNode *cls = class_of_var(v);
                if (cls) class_members(cls, true, mems);
                if (v->init) {
                    object_members(v->init, mems);
                    if (v->init->type == JSN_NewExpression)
                        class_members(class_of_var(var_of_expr(doc, jn_callee(v->init))), false, mems);
                    Str t = jslsp_infer_type(doc, v->init, 0);
                    strlist_free(owners);
                    owners_of_type(V(&t), owners);
                    str_free(&t);
                }
            } else {
                if (!api_members_empty(root)) strlist_push(owners, root);
                const JsLspApi *a = jslsp_find_api(root);
                if (a && (strcmp(a->kind, "variable") == 0 || strcmp(a->kind, "property") == 0)) {
                    Str tn = jslsp_type_name_of(C(a->signature));
                    owners_of_type(V(&tn), owners);
                    str_free(&tn);
                }
            }
        }
        Str direct = STR_INIT;
        if (!called.items[0]) str_set(&direct, root);
        for (size_t k = 1; k < parts.len && (owners->len || mems->len); k++) {
            const StrView name = V(&parts.items[k]);
            Str type = STR_INIT;
            // The file's own member first (an object literal's nested object, a method).
            const MemberDef *own = NULL;
            for (size_t i = 0; i < mems->len; i++) {
                if (sv_eq(V(&mems->items[i].name), name)) own = &mems->items[i];
            }
            MemberDefArray next_mems = ARRAY_INIT;
            if (own && own->value) {
                object_members(own->value, &next_mems);
                Str t = jslsp_infer_type(doc, own->value, 0);
                set_take(&type, &t);
            } else {
                const JsLspApi *a = find_in_owners(owners, name);
                if (a) {
                    const StrView kind = C(a->kind);
                    Str t = STR_INIT;
                    if (called.items[k])
                        t = jslsp_return_type_of(C(a->signature));
                    else if (sv_eq_cstr(kind, "property") || sv_eq_cstr(kind, "variable"))
                        t = jslsp_type_name_of(C(a->signature));
                    set_take(&type, &t);
                }
            }
            strlist_free(owners);
            Str dn = STR_INIT;
            if (direct.len) {
                str_append(&dn, V(&direct));
                str_push(&dn, '.');
                str_append(&dn, name);
            }
            if (direct.len && !called.items[k] && !api_members_empty(V(&dn))) strlist_push(owners, V(&dn));
            if (direct.len == 0 || called.items[k])
                str_clear(&direct);
            else
                str_set(&direct, V(&dn));
            str_free(&dn);
            owners_of_type(V(&type), owners);
            str_free(&type);
            move_members(mems, &next_mems);
        }
        str_free(&direct);
        strlist_free(&parts);
        array_free(&called);
    }
}

void js_lsp_completions(const JsLspDoc *doc, int line, int col, JsLspItemArray *out) {
    const uint32_t off = jslsp_off(doc, line, col);
    if (in_comment_or_string(doc, off)) return;
    const char *t = str_cstr(&doc->text);
    const StrView tv = text_of(doc);
    uint32_t ps = off;
    while (ps > 0 && is_word_byte(t[ps - 1])) ps--;
    Completion cp;
    cp.out = out;
    strmap_init(&cp.seen, 1);
    cp.prefix = sv_sub(tv, ps, off - ps);
    int pl = 0, pc = 0;
    jslsp_pos(doc, ps, &pl, &pc);
    cp.pc = pc;
    cp.col = col;
    const StrView none = sv_make(NULL, 0);

    // -- after a dot: members --
    const bool dot = ps > 0 && t[ps - 1] == '.' && !(ps > 1 && t[ps - 2] == '.');
    if (dot) {
        const uint32_t d = ps - 1;
        const uint32_t rs = receiver_start(t, d);
        const uint32_t re = (d > 0 && t[d - 1] == '?') ? d - 1 : d;
        MemberDefArray mems = ARRAY_INIT;
        StrList owners = STRLIST_INIT;
        const JsNode *obj = rs < re ? expr_at(doc, rs, re) : NULL;
        DtsVal dts = dts_none();  // what the declaration files say the receiver is
        if (obj) {
            file_members(doc, obj, &mems);
            owners_of(doc, obj, &owners);
            dts = expr_val(doc, obj, 0);
        } else if (rs < re) {
            uint32_t nk = rs;
            while (nk > 0 && (t[nk - 1] == ' ' || t[nk - 1] == '\t')) nk--;
            const bool after_new = nk >= 3 && sv_eq_cstr(sv_sub(tv, nk - 3, 3), "new") && (nk < 4 || !is_word_byte(t[nk - 4]));
            const StrView recv = sv_sub(tv, rs, re - rs);
            dts = dts_val_of_text(doc, off, recv, after_new);
            // A half-typed `foo.` usually broke its statement out of the tree: go by the text.
            members_by_text(doc, off, recv, &mems, &owners);
        }
        for (size_t i = 0; i < mems.len; i++)
            add_item(&cp, V(&mems.items[i].name), is_function(mems.items[i].value) ? JS_LSP_KIND_METHOD : JS_LSP_KIND_PROPERTY,
                     none, none);
        dts_members(dts, &cp);
        for (size_t i = 0; i < owners.len; i++) {
            const JsApiPtrArray *ms = jslsp_api_members(V(&owners.items[i]));
            for (size_t k = 0; ms && k < ms->len; k++) {
                const JsLspApi *a = ms->items[k];
                add_item(&cp, api_short_name(a), completion_kind_of_api(a), first_sig_line(a->signature), C(a->doc));
            }
        }
        // Whatever the receiver: the member names this file uses elsewhere.
        for (size_t i = 0; i < doc->hits.len; i++) {
            const JsHit *h = &doc->hits.items[i];
            if (h->member && h->node->type == JSN_Identifier && !(h->start <= off && off <= h->end))
                add_item(&cp, h->node->str, JS_LSP_KIND_FIELD, none, none);
        }
        members_free(&mems);
        strlist_free(&owners);
        strmap_free(&cp.seen);
        return;
    }

    // -- names in scope, innermost first --
    // TypeScript: a type position (`x: |`, `as |`, `Array<|`) wants types, anywhere else values.
    const bool type_pos = in_type_position(doc, ps);
    if (type_pos) {
        for (const JsScope *s = jslsp_scope_at(doc, off); s; s = s->parent) {
            for (size_t i = 0; i < s->vars.len; i++) {
                const JsVar *v = s->vars.items[i];
                if (!(v->ns & JS_NS_TYPE) || v->ids.len == 0) continue;
                if (v->ids.items[0]->start <= off && off <= v->ids.items[0]->end) continue;
                const JsLspItemKind kind = v->kind == JSV_TYPE_PARAM ? JS_LSP_KIND_VALUE
                                           : v->kind == JSV_CLASS    ? JS_LSP_KIND_CLASS
                                           : v->kind == JSV_ENUM     ? JS_LSP_KIND_STRUCT
                                           : v->kind == JSV_NAMESPACE || v->kind == JSV_IMPORT ? JS_LSP_KIND_MODULE
                                                                                                : JS_LSP_KIND_INTERFACE;
                const char *detail = v->kind == JSV_TYPE_PARAM   ? "type parameter"
                                     : v->kind == JSV_TYPE_ALIAS ? "type"
                                     : v->kind == JSV_INTERFACE  ? "interface"
                                     : v->kind == JSV_ENUM       ? "enum"
                                     : v->kind == JSV_IMPORT     ? "import"
                                     : v->kind == JSV_NAMESPACE  ? "namespace"
                                                                 : "class";
                add_item(&cp, v->name, kind, C(detail), none);
            }
        }
        static const char *const kTypeWords[] = {"string", "number", "boolean", "bigint", "symbol", "object", "unknown",
                                                 "any",    "never",  "void",    "undefined", "null", "keyof", "typeof",
                                                 "readonly", "infer", "unique", "asserts", "is",   "extends"};
        for (size_t i = 0; i < sizeof kTypeWords / sizeof kTypeWords[0]; i++)
            add_item(&cp, C(kTypeWords[i]), JS_LSP_KIND_KEYWORD, none, none);
        const JsApiPtrArray *globals = jslsp_api_globals();
        for (size_t i = 0; globals && i < globals->len; i++) {
            const JsLspApi *a = globals->items[i];
            const StrView kind = C(a->kind);
            if (!sv_eq_cstr(kind, "interface") && !sv_eq_cstr(kind, "type") && !sv_eq_cstr(kind, "class")) continue;
            if (cp.prefix.len || strcmp(a->origin, "es") == 0)
                add_item(&cp, C(a->name), sv_eq_cstr(kind, "class") ? JS_LSP_KIND_CLASS : JS_LSP_KIND_INTERFACE,
                         first_sig_line(a->signature), C(a->doc));
        }
        strmap_free(&cp.seen);
        return;
    }
    for (const JsScope *s = jslsp_scope_at(doc, off); s; s = s->parent) {
        for (size_t i = 0; i < s->vars.len; i++) {
            const JsVar *v = s->vars.items[i];
            // A let/const below the cursor in the same block is not usable yet; a var/function is.
            if (v->ids.len && v->ids.items[0]->start <= off && off <= v->ids.items[0]->end) continue;
            if (!(v->ns & JS_NS_VALUE)) continue;  // an interface, a type alias, a type parameter
            Str detail = STR_INIT;
            if (v->kind == JSV_PARAM)
                str_append_cstr(&detail, "parameter");
            else if (v->kind == JSV_IMPORT)
                str_append_cstr(&detail, "import");
            else if (v->kind == JSV_FUNCTION && v->decl)
                append_function_head(&detail, doc, v->decl, v->name);
            else if (v->ids.len == 0)
                ;
            else
                str_append_cstr(&detail, kind_word(v->kind));
            add_item(&cp, v->name, completion_kind_of_var(v), V(&detail), none);
            str_free(&detail);
        }
    }
    for (const UMapNode *g = umap_first(&doc->implicit_globals); g; g = g->next)
        add_item(&cp, V(&g->key), JS_LSP_KIND_VARIABLE, C("global"), none);
    for (size_t i = 0; i < sizeof kKeywords / sizeof kKeywords[0]; i++)
        add_item(&cp, C(kKeywords[i]), JS_LSP_KIND_KEYWORD, none, none);
    if (cp.prefix.len) {
        const JsApiPtrArray *globals = jslsp_api_globals();
        for (size_t i = 0; globals && i < globals->len; i++) {
            const JsLspApi *a = globals->items[i];
            const StrView kind = C(a->kind);
            if (sv_eq_cstr(kind, "interface") || sv_eq_cstr(kind, "type")) continue;
            add_item(&cp, C(a->name), completion_kind_of_api(a), first_sig_line(a->signature), C(a->doc));
        }
    }
    // Document words.
    if (cp.prefix.len) {
        size_t i = 0;
        while (i < tv.len) {
            if (!is_word_byte(t[i]) || (i > 0 && is_word_byte(t[i - 1]))) {
                i++;
                continue;
            }
            size_t j = i;
            while (j < tv.len && is_word_byte(t[j])) j++;
            if (j - i >= 3 && !(i <= off && off <= j) && !isdigit((unsigned char)t[i]))
                add_item(&cp, sv_sub(tv, i, j - i), JS_LSP_KIND_TEXT, none, none);
            i = j;
        }
    }
    strmap_free(&cp.seen);
}

// ---- signature help --------------------------------------------------------------------------------------------

static void push_param(StrList *params, StrView p, bool skip_empty) {
    while (p.len && p.ptr[0] == ' ') p = sv_tail(p, 1);
    if (skip_empty && p.len == 0) return;
    strlist_push(params, p);
}

// Splits "(a: T, b?: U): R" (or "(a, b)") into the parameter substrings and their offsets.
static void split_params(StrView label, size_t open, StrList *params) {
    int depth = 0;
    size_t start = open + 1;
    for (size_t i = open; i < label.len; i++) {
        const char c = label.ptr[i];
        if (c == '(' || c == '[' || c == '{' || c == '<') depth++;
        if (c == ')' || c == ']' || c == '}' || (c == '>' && i > 0 && label.ptr[i - 1] != '=')) {
            depth--;
            if (depth == 0 && c == ')') {
                push_param(params, sv_sub(label, start, i - start), true);
                return;
            }
        }
        if (c == ',' && depth == 1) {
            push_param(params, sv_sub(label, start, i - start), false);
            start = i + 1;
        }
    }
}

static size_t params_open(StrView label, size_t from) {
    // Skip a leading generic list "<T>(...)".
    size_t i = from;
    if (i < label.len && label.ptr[i] == '<') {
        int d = 0;
        for (; i < label.len; i++) {
            if (label.ptr[i] == '<') d++;
            if (label.ptr[i] == '>' && label.ptr[i - 1] != '=' && --d == 0) {
                i++;
                break;
            }
        }
    }
    return i < label.len && label.ptr[i] == '(' ? i : SV_NPOS;
}

static bool last_is_rest(const StrList *ps) { return ps->len && sv_starts_with(V(&ps->items[ps->len - 1]), C("...")); }

void js_lsp_sig_init(JsLspSigHelp *s) { memset(s, 0, sizeof *s); }

static void overloads_clear(JsLspOverloadArray *a) {
    for (size_t i = 0; i < a->len; i++) {
        str_free(&a->items[i].label);
        strlist_free(&a->items[i].params);
        str_free(&a->items[i].documentation);
    }
    array_free(a);
}

void js_lsp_sig_free(JsLspSigHelp *s) {
    str_free(&s->label);
    strlist_free(&s->params);
    str_free(&s->documentation);
    overloads_clear(&s->overloads);
    memset(s, 0, sizeof *s);
}

typedef struct SigCtx {
    const JsLspDoc *doc;
    JsLspSigHelp *sh;
    int commas;
} SigCtx;

static void clamp_active_param(JsLspSigHelp *sh, int commas) {
    const int n = (int)sh->params.len;
    sh->active_param = commas;
    if (n > 0 && last_is_rest(&sh->params) && sh->active_param >= n) sh->active_param = n - 1;
}

static void fill_from_function(SigCtx *c, const JsNode *fn, StrView name) {
    JsLspSigHelp *sh = c->sh;
    sh->found = true;
    str_set(&sh->label, name);
    str_push(&sh->label, '(');
    for (uint32_t k = 0; k < jn_params(fn).count; k++) {
        const JsNode *p = jn_params(fn).items[k];
        if (!p) continue;
        Str ptxt = one_line(slice(c->doc, p->start, p->end), 40);
        if (k) str_append_cstr(&sh->label, ", ");
        strlist_push(&sh->params, V(&ptxt));
        str_append(&sh->label, V(&ptxt));
        str_free(&ptxt);
    }
    str_push(&sh->label, ')');
    Str d = jslsp_doc_comment_for(c->doc, fn);
    set_take(&sh->documentation, &d);
    clamp_active_param(sh, c->commas);
}

static bool fill_from_api(SigCtx *c, const JsLspApi *a, StrView sig_line) {
    JsLspSigHelp *sh = c->sh;
    const size_t po = params_open(sig_line, 0);
    if (po == SV_NPOS) return false;
    sh->found = true;
    const StrView short_name = api_short_name(a);
    str_set(&sh->label, short_name);
    str_append(&sh->label, sig_line);
    split_params(V(&sh->label), short_name.len + po, &sh->params);
    str_set(&sh->documentation, C(a->doc));
    clamp_active_param(sh, c->commas);
    return true;
}

static bool pick_overload(SigCtx *c, const JsLspApi *a) {
    StrView sig = C(a->signature);
    if (strcmp(a->kind, "class") == 0) {
        // "{ new (x: T): C; ... }" -> "(x: T): C"
        const size_t at = sv_find(sig, C("new ("), 0);
        if (at == SV_NPOS) return false;
        sig = sv_tail(sig, at + 4);
        int d = 0;
        size_t e = 0;
        for (; e < sig.len; e++) {
            if (sig.ptr[e] == '(') d++;
            if (sig.ptr[e] == ')' && --d == 0) break;
        }
        const size_t semi = sv_find_char(sig, ';', e);
        sig = sv_sub(sig, 0, semi);
    }
    // The first overload with enough parameters for the cursor.
    StrList lines = STRLIST_INIT;
    size_t s = 0;
    while (s <= sig.len) {
        size_t nl = sv_find_char(sig, '\n', s);
        if (nl == SV_NPOS) nl = sig.len;
        strlist_push(&lines, sv_sub(sig, s, nl - s));
        s = nl + 1;
    }
    bool r = false;
    bool done = false;
    for (size_t i = 0; i < lines.len && !done; i++) {
        const StrView l = V(&lines.items[i]);
        StrList ps = STRLIST_INIT;
        const size_t po = params_open(l, 0);
        if (po != SV_NPOS) {
            split_params(l, po, &ps);
            const bool rest = last_is_rest(&ps);
            if ((int)ps.len > c->commas || rest) {
                r = fill_from_api(c, a, l);
                done = true;
            }
        }
        strlist_free(&ps);
    }
    if (!done) r = lines.len && fill_from_api(c, a, V(&lines.items[0]));
    strlist_free(&lines);
    return r;
}

static const JsVar *find_from(const JsScope *scope, StrView name) {
    const JsVar *v = NULL;
    for (const JsScope *s = scope; s && !v; s = s->parent) v = jslsp_scope_find(s, name);
    return v;
}

// What a declaration file declares: a module's function, a class's constructors, a method --
// every overload, the first that can take the argument at the cursor active. True when it did.
static bool signature_from_dts(SigCtx *c, const JsScope *scope, StrView callee, size_t dotp, StrView last,
                               uint32_t cs, uint32_t open) {
    const JsLspDoc *doc = c->doc;
    JsLspSigHelp *sh = c->sh;
    DtsVal target;
    if (dotp == SV_NPOS) {
        target = var_val(doc, find_from(scope, callee), 0);
    } else {
        const StrView recv = sv_sub(callee, 0, dotp);
        const JsNode *obj = expr_at(doc, cs, cs + (uint32_t)recv.len);
        target = member_of(obj ? expr_val(doc, obj, 0) : dts_val_of_text(doc, open, recv, false), last);
    }
    target = resolved(target);
    const JsDtsSignatureArray *sigs = NULL;
    StrView name = sv_make(NULL, 0), fallback_doc = sv_make(NULL, 0);
    if (target.k == DV_FUNCTION) {
        sigs = &target.decl->sigs;
        name = V(&target.decl->name);
        fallback_doc = V(&target.decl->doc);
    } else if (target.k == DV_METHOD) {
        sigs = &target.member->sigs;
        name = V(&target.member->name);
        for (size_t k = 0; k < sigs->len; k++) {
            if (fallback_doc.len == 0) fallback_doc = V(&sigs->items[k].doc);
        }
    } else if (target.k == DV_CLASS) {
        sigs = &target.decl->sigs;
        name = V(&target.decl->name);
        fallback_doc = V(&target.decl->doc);
    }
    if (!sigs) return false;
    JsDtsSignature no_args;
    memset(&no_args, 0, sizeof no_args);
    no_args.params = str_from_cstr("()");
    const JsDtsSignature *items = sigs->items;
    size_t count = sigs->len;
    if (count == 0) {
        items = &no_args;
        count = 1;
    }
    sh->found = true;
    int active = -1;
    for (size_t k = 0; k < count; k++) {
        const JsDtsSignature *sg = &items[k];
        JsLspOverload o;
        memset(&o, 0, sizeof o);
        js_dts_signature_label(&o.label, sg, name);
        const size_t po = params_open(V(&o.label), name.len);
        if (po != SV_NPOS) split_params(V(&o.label), po, &o.params);
        str_set(&o.documentation, V(&sg->doc));
        if (target.k == DV_CLASS && target.decl->doc.len) {
            str_set(&o.documentation, V(&target.decl->doc));
            if (sg->doc.len) {
                str_append_cstr(&o.documentation, "\n\n");
                str_append(&o.documentation, V(&sg->doc));
            }
        } else if (o.documentation.len == 0) {
            str_set(&o.documentation, fallback_doc);
        }
        const bool rest = last_is_rest(&o.params);
        if (active < 0 && ((int)o.params.len > c->commas || rest || (c->commas == 0 && o.params.len == 0)))
            active = (int)k;
        array_push(&sh->overloads, o);
    }
    str_free(&no_args.params);
    if (active < 0) active = 0;
    sh->active_signature = active;
    const JsLspOverload *a = &sh->overloads.items[(size_t)active];
    str_set(&sh->label, V(&a->label));
    strlist_copy(&sh->params, &a->params);
    str_set(&sh->documentation, V(&a->documentation));
    clamp_active_param(sh, c->commas);
    if (sh->overloads.len == 1) overloads_clear(&sh->overloads);
    return true;
}

void js_lsp_signature_at(const JsLspDoc *doc, int line, int col, JsLspSigHelp *sh) {
    const uint32_t off = jslsp_off(doc, line, col);
    if (in_comment_or_string(doc, off)) return;
    const char *t = str_cstr(&doc->text);
    const StrView tv = text_of(doc);
    // Back to the unmatched '(' of the call, counting commas at its depth.
    int depth = 0, commas = 0;
    uint32_t i = off;
    uint32_t open = UINT32_MAX;
    const uint32_t limit = off > 20000 ? off - 20000 : 0;
    while (i > limit) {
        const char c = t[i - 1];
        if (c == ')' || c == ']' || c == '}') {
            depth++;
        } else if (c == '(' || c == '[' || c == '{') {
            if (depth == 0) {
                if (c == '(') open = i - 1;
                break;
            }
            depth--;
        } else if (c == ',' && depth == 0) {
            commas++;
        } else if (c == ';' && depth == 0) {
            break;
        } else if (c == '"' || c == '\'' || c == '`') {
            // Skip a string backwards.
            uint32_t j = i - 1;
            while (j > limit && !(t[j - 1] == c && (j < 2 || t[j - 2] != '\\'))) j--;
            if (j > limit) i = j;
        }
        i--;
    }
    if (open == UINT32_MAX) return;
    uint32_t ce = open;
    while (ce > 0 && (t[ce - 1] == ' ' || t[ce - 1] == '\t')) ce--;
    const uint32_t cs = receiver_start(t, ce);
    if (cs >= ce) return;
    const StrView callee = sv_sub(tv, cs, ce - cs);
    // The last name of the callee chain.
    const size_t dotp = sv_rfind_char(callee, '.');
    const StrView last = dotp == SV_NPOS ? callee : sv_tail(callee, dotp + 1);
    if (!jslsp_is_identifier_name(last) || jslsp_is_reserved_word(last)) {
        if (!sv_eq_cstr(last, "eval")) return;
    }
    const JsScope *scope = jslsp_scope_at(doc, open);
    SigCtx c;
    c.doc = doc;
    c.sh = sh;
    c.commas = commas;

    if (signature_from_dts(&c, scope, callee, dotp, last, cs, open)) return;

    if (dotp == SV_NPOS) {
        // A plain name: local function, local class, else the vocabulary.
        const JsVar *v = find_from(scope, callee);
        if (v) {
            const JsNode *fn = NULL;
            if ((v->kind == JSV_FUNCTION || v->kind == JSV_FUNCTION_NAME) && v->decl)
                fn = v->decl;
            else if (v->init && is_function(v->init))
                fn = v->init;
            const JsNode *cls = class_of_var(v);
            if (cls && jn_body(cls)) {
                const JsNodeList *list = &jn_body_list(jn_body(cls));
                for (uint32_t k = 0; k < list->count; k++) {
                    const JsNode *m = list->items[k];
                    if (m && m->type == JSN_MethodDefinition && sv_eq_cstr(m->kind, "constructor")) fn = jn_value(m);
                }
                if (!fn) {
                    sh->found = true;
                    str_set(&sh->label, callee);
                    str_append_cstr(&sh->label, "()");
                    return;
                }
            }
            if (fn) fill_from_function(&c, fn, callee);
            return;
        }
        const JsLspApi *a = jslsp_find_api(callee);
        if (a) pick_overload(&c, a);
        return;
    }
    // obj.method(: the file's members first, then the vocabulary.
    const StrView recv = sv_sub(callee, 0, dotp);
    const JsNode *obj = expr_at(doc, cs, cs + (uint32_t)recv.len);
    if (obj) {
        MemberDefArray ms = ARRAY_INIT;
        file_members(doc, obj, &ms);
        for (size_t k = 0; k < ms.len; k++) {
            if (sv_eq(V(&ms.items[k].name), last) && is_function(ms.items[k].value)) {
                fill_from_function(&c, ms.items[k].value, last);
                members_free(&ms);
                return;
            }
        }
        members_free(&ms);
        StrList owners = STRLIST_INIT;
        owners_of(doc, obj, &owners);
        const JsLspApi *a = find_in_owners(&owners, last);
        strlist_free(&owners);
        if (a) {
            pick_overload(&c, a);
            return;
        }
    }
    const JsLspApi *a = find_api2(recv, last);
    if (a) {
        pick_overload(&c, a);
        return;
    }
    a = guess_member_api(last);
    if (a) pick_overload(&c, a);
}

// ---- navigation ------------------------------------------------------------------------------------------------

static const JsNode *label_target(const JsLspDoc *doc, const JsNode *label) {
    for (const JsNode *p = jslsp_parent(doc, label); p; p = jslsp_parent(doc, p)) {
        if (p->type == JSN_LabeledStatement && jn_label(p) && sv_eq(jn_label(p)->str, label->str)) return jn_label(p);
        if (is_function(p)) break;
    }
    return NULL;
}

static void label_uses(const JsLspDoc *doc, const JsNode *decl, NodeList *out) {
    array_push(out, decl);
    for (size_t i = 0; i < doc->hits.len; i++) {
        const JsHit *h = &doc->hits.items[i];
        if (h->label && h->node != decl && label_target(doc, h->node) == decl) array_push(out, h->node);
    }
}

void js_lsp_definition(const JsLspDoc *doc, int line, int col, JsLspRangeArray *out) {
    const JsHit *h = jslsp_hit_at(doc, jslsp_off(doc, line, col));
    if (!h) return;
    if (h->var) {
        if (h->var->ids.len)
            array_push(out, jslsp_range(doc, h->var->ids.items[0]->start, h->var->ids.items[0]->end));
        return;
    }
    if (h->ref) {
        // A global the file assigns somewhere: the first assignment.
        for (size_t i = 0; i < doc->through.len; i++) {
            const JsRef *r = doc->through.items[i];
            if (r->write && sv_eq(r->id->str, h->node->str)) {
                array_push(out, jslsp_range(doc, r->id->start, r->id->end));
                break;
            }
        }
        return;
    }
    if (h->label) {
        const JsNode *t = label_target(doc, h->node);
        if (t) array_push(out, jslsp_range(doc, t->start, t->end));
        return;
    }
    if (h->member) {
        const JsNode *p = jslsp_parent(doc, h->node);
        if (p && p->type == JSN_MemberExpression && jn_property(p) == h->node) {
            MemberDefArray ms = ARRAY_INIT;
            file_members(doc, jn_object(p), &ms);
            for (size_t i = 0; i < ms.len; i++) {
                if (sv_eq(V(&ms.items[i].name), h->node->str) && ms.items[i].key) {
                    array_push(out, jslsp_range(doc, ms.items[i].key->start, ms.items[i].key->end));
                    break;
                }
            }
            members_free(&ms);
        }
    }
}

static int cmp_range_pos(const JsLspRange *a, const JsLspRange *b) {
    // std::sort's `less`: a before b; equal positions compare equal.
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    if (a->col != b->col) return a->col < b->col ? -1 : 1;
    return 0;
}

static int cmp_refs(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return cmp_range_pos(&((const JsLspRef *)a)->range, &((const JsLspRef *)b)->range);
}

static void push_ref(JsLspRefArray *out, JsLspRange r, bool def, bool write) {
    JsLspRef x;
    x.range = r;
    x.is_definition = def;
    x.is_write = write;
    array_push(out, x);
}

void js_lsp_references(const JsLspDoc *doc, int line, int col, JsLspRefArray *out) {
    const JsHit *h = jslsp_hit_at(doc, jslsp_off(doc, line, col));
    if (!h) return;
    const size_t base = out->len;
    if (h->var) {
        for (size_t i = 0; i < h->var->ids.len; i++) {
            const JsNode *id = h->var->ids.items[i];
            push_ref(out, jslsp_range(doc, id->start, id->end), true, true);
        }
        for (size_t i = 0; i < h->var->refs.len; i++) {
            const JsRef *r = h->var->refs.items[i];
            push_ref(out, jslsp_range(doc, r->id->start, r->id->end), false, r->write);
        }
    } else if (h->ref) {
        for (size_t i = 0; i < doc->through.len; i++) {
            const JsRef *r = doc->through.items[i];
            if (sv_eq(r->id->str, h->node->str))
                push_ref(out, jslsp_range(doc, r->id->start, r->id->end), false, r->write);
        }
    } else if (h->label) {
        const JsNode *hp = jslsp_parent(doc, h->node);
        const JsNode *decl = hp && hp->type == JSN_LabeledStatement ? h->node : label_target(doc, h->node);
        if (decl) {
            NodeList uses = ARRAY_INIT;
            label_uses(doc, decl, &uses);
            for (size_t i = 0; i < uses.len; i++)
                push_ref(out, jslsp_range(doc, uses.items[i]->start, uses.items[i]->end), uses.items[i] == decl, false);
            array_free(&uses);
        }
    } else if (h->member) {
        // Members are not typed: every use of the same property name in the file.
        for (size_t i = 0; i < doc->hits.len; i++) {
            const JsHit *o = &doc->hits.items[i];
            if (o->member && sv_eq(o->node->str, h->node->str)) {
                const JsNode *p = jslsp_parent(doc, o->node);
                const bool def = p && p->type != JSN_MemberExpression;
                bool write = false;
                if (p && p->type == JSN_MemberExpression) {
                    const JsNode *pp = jslsp_parent(doc, p);
                    write = pp && pp->type == JSN_AssignmentExpression && jn_left(pp) == p;
                }
                push_ref(out, jslsp_range(doc, o->start, o->end), def, write || def);
            }
        }
    }
    sort_like_std(out->items + base, out->len - base, sizeof *out->items, cmp_refs, NULL);
}

// ---- rename ----------------------------------------------------------------------------------------------------

void js_lsp_edits_free(JsLspEditArray *a) {
    for (size_t i = 0; i < a->len; i++) str_free(&a->items[i].new_text);
    array_free(a);
}

void js_lsp_rename_result_init(JsLspRenameResult *r) { memset(r, 0, sizeof *r); }

void js_lsp_rename_result_free(JsLspRenameResult *r) {
    str_free(&r->placeholder);
    memset(r, 0, sizeof *r);
}

void js_lsp_prepare_rename(const JsLspDoc *doc, int line, int col, JsLspRenameResult *t) {
    const JsHit *h = jslsp_hit_at(doc, jslsp_off(doc, line, col));
    if (!h) return;
    if ((h->var && h->var->kind != JSV_ARGUMENTS && h->var->ids.len) || h->label) {
        t->found = true;
        t->range = jslsp_range(doc, h->start, h->end);
        str_set(&t->placeholder, h->node->str);
    }
}

static bool is_ancestor_or_self(const JsScope *anc, const JsScope *s) {
    for (; s; s = s->parent) {
        if (s == anc) return true;
    }
    return false;
}

static int cmp_edits(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return cmp_range_pos(&((const JsLspEdit *)a)->range, &((const JsLspEdit *)b)->range);
}

static void push_edit(JsLspEditArray *out, JsLspRange r, StrView text) {
    JsLspEdit e;
    e.range = r;
    e.new_text = str_from(text);
    array_push(out, e);
}

static bool rename_error(Str *error, Str *msg) {
    if (error)
        set_take(error, msg);
    else
        str_free(msg);
    return false;
}

bool js_lsp_rename(const JsLspDoc *doc, int line, int col, StrView new_name, JsLspEditArray *out, Str *error) {
    const JsHit *h = jslsp_hit_at(doc, jslsp_off(doc, line, col));
    Str msg = STR_INIT;
    if (!h || (!h->var && !h->label)) {
        str_append_cstr(&msg, "nothing to rename here (only variables, functions, classes, parameters and labels)");
        return rename_error(error, &msg);
    }
    if (!jslsp_is_identifier_name(new_name) || jslsp_is_reserved_word(new_name)) {
        str_append_cstr(&msg, "'");
        str_append(&msg, new_name);
        str_append_cstr(&msg, "' is not a valid JavaScript name");
        return rename_error(error, &msg);
    }
    if (h->label) {
        const JsNode *hp = jslsp_parent(doc, h->node);
        const JsNode *decl = hp && hp->type == JSN_LabeledStatement ? h->node : label_target(doc, h->node);
        if (!decl) {
            str_append_cstr(&msg, "no label to rename");
            return rename_error(error, &msg);
        }
        NodeList uses = ARRAY_INIT;
        label_uses(doc, decl, &uses);
        for (size_t i = 0; i < uses.len; i++)
            push_edit(out, jslsp_range(doc, uses.items[i]->start, uses.items[i]->end), new_name);
        array_free(&uses);
        return true;
    }
    const JsVar *v = h->var;
    if (v->kind == JSV_ARGUMENTS || v->ids.len == 0) {
        str_append_cstr(&msg, "'arguments' cannot be renamed");
        return rename_error(error, &msg);
    }
    if (sv_eq(new_name, v->name)) return true;
    // 1. Something of that name in the same scope.
    {
        const JsVar *o = jslsp_scope_find(v->scope, new_name);
        if (o) {
            str_append_cstr(&msg, "'");
            str_append(&msg, new_name);
            str_append_cstr(&msg, "' is already declared in this scope");
            if (o->ids.len) {
                str_append_cstr(&msg, " (line ");
                append_int(&msg, jslsp_line_of(doc, o->ids.items[0]->start) + 1);
                str_append_cstr(&msg, ")");
            }
            return rename_error(error, &msg);
        }
    }
    // 2. A use of v that would resolve to a nearer declaration of the new name.
    for (size_t i = 0; i < v->refs.len; i++) {
        const JsRef *r = v->refs.items[i];
        for (const JsScope *s = r->from; s && s != v->scope; s = s->parent) {
            const JsVar *o = jslsp_scope_find(s, new_name);
            if (o) {
                str_append_cstr(&msg, "'");
                str_append(&msg, new_name);
                str_append_cstr(&msg, "' would be captured by the declaration");
                if (o->ids.len == 0) {
                    str_append_cstr(&msg, " of 'arguments'");
                } else {
                    str_append_cstr(&msg, " on line ");
                    append_int(&msg, jslsp_line_of(doc, o->ids.items[0]->start) + 1);
                }
                return rename_error(error, &msg);
            }
        }
    }
    // 3. A use of an outer (or global) `new_name` inside v's scope would now find v.
    for (size_t i = 0; i < doc->refs.len; i++) {
        const JsRef *r = doc->refs.items[i];
        if (!sv_eq(r->id->str, new_name)) continue;
        const bool outer = !r->var || (r->var->scope != v->scope && is_ancestor_or_self(r->var->scope, v->scope));
        if (outer && is_ancestor_or_self(v->scope, r->from)) {
            str_append_cstr(&msg, "renaming would hide the outer '");
            str_append(&msg, new_name);
            str_append_cstr(&msg, "' used on line ");
            append_int(&msg, jslsp_line_of(doc, r->id->start) + 1);
            return rename_error(error, &msg);
        }
    }
    const StrView old = v->name;
    JsLspEditArray edits = ARRAY_INIT;
    Str text = STR_INIT;
    for (size_t i = 0; i < v->ids.len; i++) {
        const JsNode *id = v->ids.items[i];
        const JsNode *p = jslsp_parent(doc, id);
        str_set(&text, new_name);
        if (p && p->type == JSN_Property && jn_has(p, JS_FLAG_SHORTHAND)) {
            str_set(&text, old);
            str_append_cstr(&text, ": ");
            str_append(&text, new_name);
        }
        if (p && p->type == JSN_AssignmentPattern) {
            const JsNode *pp = jslsp_parent(doc, p);
            if (pp && pp->type == JSN_Property && jn_has(pp, JS_FLAG_SHORTHAND)) {
                str_set(&text, old);
                str_append_cstr(&text, ": ");
                str_append(&text, new_name);
            }
        }
        if (p && p->type == JSN_ImportSpecifier && jn_imported(p) && jn_imported(p)->start == id->start) {
            str_set(&text, old);
            str_append_cstr(&text, " as ");
            str_append(&text, new_name);
        }
        push_edit(&edits, jslsp_range(doc, id->start, id->end), V(&text));
    }
    for (size_t i = 0; i < v->refs.len; i++) {
        const JsRef *r = v->refs.items[i];
        str_set(&text, new_name);
        if (r->shorthand) {
            str_set(&text, old);
            str_append_cstr(&text, ": ");
            str_append(&text, new_name);
        }
        if (r->export_ref) {
            const JsNode *p = jslsp_parent(doc, r->id);
            if (p && jn_exported(p) && jn_exported(p)->start == r->id->start) {
                str_set(&text, new_name);
                str_append_cstr(&text, " as ");
                str_append(&text, old);
            }
        }
        push_edit(&edits, jslsp_range(doc, r->id->start, r->id->end), V(&text));
    }
    str_free(&text);
    sort_like_std(edits.items, edits.len, sizeof *edits.items, cmp_edits, NULL);
    // std::unique: keep the first of each run of equal positions.
    const size_t base = out->len;
    for (size_t i = 0; i < edits.len; i++) {
        if (out->len > base && cmp_range_pos(&array_last(out).range, &edits.items[i].range) == 0) {
            str_free(&edits.items[i].new_text);
            continue;
        }
        array_push(out, edits.items[i]);
    }
    array_free(&edits);
    return true;
}

// ---- outline ---------------------------------------------------------------------------------------------------

typedef struct Outline {
    const JsLspDoc *doc;
    JsLspSymArray *out;
    size_t base;  // out's entries before this outline (parents index from here)
} Outline;

static int outline_add(Outline *o, StrView name, StrView detail, JsLspSymKind kind, const JsNode *whole,
                       const JsNode *sel, int parent) {
    JsLspSym s;
    s.name = str_from(name);
    s.detail = str_from(detail);
    s.kind = kind;
    s.range = jslsp_range(o->doc, whole->start, whole->end);
    s.sel_range = jslsp_range(o->doc, sel->start, sel->end);
    s.parent = parent;
    array_push(o->out, s);
    return (int)(o->out->len - o->base) - 1;
}

// outline_add taking an owned detail.
static int outline_add_d(Outline *o, StrView name, Str *detail, JsLspSymKind kind, const JsNode *whole,
                         const JsNode *sel, int parent) {
    const int r = outline_add(o, name, V(detail), kind, whole, sel, parent);
    str_free(detail);
    return r;
}

static void outline_statement(Outline *o, const JsNode *s, int parent, int depth);

static const JsNode *outline_decl_of(const JsNode *s) {
    return s && (s->type == JSN_ExportNamedDeclaration || s->type == JSN_ExportDefaultDeclaration) ? jn_declaration(s)
                                                                                                   : s;
}

static void outline_statements(Outline *o, const JsNodeList *list, int parent, int depth) {
    // TypeScript: overload signatures are listed by their implementation (or once, if none).
    StrMap fns, sigs;
    strmap_init(&fns, 1);
    strmap_init(&sigs, 1);
    for (uint32_t i = 0; i < list->count; i++) {
        const JsNode *d = outline_decl_of(list->items[i]);
        if (d && d->type == JSN_FunctionDeclaration && jn_id(d)) strmap_put(&fns, jn_id(d)->str, NULL);
    }
    for (uint32_t i = 0; i < list->count; i++) {
        const JsNode *s = list->items[i];
        const JsNode *d = outline_decl_of(s);
        if (d && d->type == JSN_TSDeclareFunction && jn_id(d)) {
            if (strmap_has(&fns, jn_id(d)->str)) continue;
            bool added = false;
            strmap_put(&sigs, jn_id(d)->str, &added);
            if (!added) continue;
        }
        outline_statement(o, s, parent, depth);
    }
    strmap_free(&fns);
    strmap_free(&sigs);
}

static Str key_text(const JsLspDoc *doc, const JsNode *m, const JsNode *k, bool private_names) {
    Str kn = STR_INIT;
    if (jn_has(m, JS_FLAG_COMPUTED)) {
        str_push(&kn, '[');
        append_one_line(&kn, slice(doc, k->start, k->end), 30);
        str_push(&kn, ']');
    } else if (private_names && k->type == JSN_PrivateIdentifier) {
        str_push(&kn, '#');
        str_append(&kn, k->str);
    } else if (k->type == JSN_Literal) {
        str_append(&kn, k->str2.len == 0 ? k->str : k->str2);
    } else {
        str_append(&kn, k->str);
    }
    return kn;
}

// TypeScript: an interface's or type literal's members.
static void outline_type_members(Outline *o, const JsNodeList *list, int parent) {
    for (uint32_t i = 0; i < list->count; i++) {
        const JsNode *m = list->items[i];
        if (!m || !jn_key(m) || (m->type != JSN_TSPropertySignature && m->type != JSN_TSMethodSignature)) continue;
        const JsNode *k = jn_key(m);
        Str kn = key_text(o->doc, m, k, false);
        Str d = STR_INIT;
        if (m->type == JSN_TSMethodSignature) {
            append_params_text(&d, o->doc, m);
            append_return_text(&d, o->doc, m);
            outline_add_d(o, V(&kn), &d, JS_LSP_SYM_METHOD, m, k, parent);
        } else {
            append_annotation_text(&d, o->doc, m);
            outline_add_d(o, V(&kn), &d, JS_LSP_SYM_PROPERTY, m, k, parent);
        }
        str_free(&kn);
    }
}

static void outline_ts_declaration(Outline *o, const JsNode *s, int parent, int depth) {
    const JsLspDoc *doc = o->doc;
    switch (s->type) {
        case JSN_TSInterfaceDeclaration: {
            if (!jn_id(s)) return;
            Str d = STR_INIT;
            append_type_params_text(&d, doc, s);
            const int me = outline_add_d(o, jn_id(s)->str, &d, JS_LSP_SYM_INTERFACE, s, jn_id(s), parent);
            if (jn_body(s)) outline_type_members(o, &jn_body_list(jn_body(s)), me);
            return;
        }
        case JSN_TSTypeAliasDeclaration: {
            if (!jn_id(s)) return;
            Str d = STR_INIT;
            append_type_params_text(&d, doc, s);
            const int me = outline_add_d(o, jn_id(s)->str, &d, JS_LSP_SYM_STRUCT, s, jn_id(s), parent);
            const JsNode *t = jn_typeAnnotation(s);
            if (t && t->type == JSN_TSTypeLiteral) outline_type_members(o, &jn_members(t), me);
            return;
        }
        case JSN_TSEnumDeclaration: {
            if (!jn_id(s)) return;
            const int me = outline_add(o, jn_id(s)->str, C(jn_has_ts(s, JS_TS_CONST) ? "const" : ""), JS_LSP_SYM_ENUM,
                                       s, jn_id(s), parent);
            const JsNodeList *members = jn_body(s) ? &jn_members(jn_body(s)) : &jn_members(s);
            for (uint32_t i = 0; i < members->count; i++) {
                const JsNode *m = members->items[i];
                if (!m || !jn_id(m)) continue;
                const JsNode *k = jn_id(m);
                const StrView kn = k->type == JSN_Literal ? k->str2 : k->str;
                Str d = STR_INIT;
                if (jn_initializer(m)) append_one_line(&d, slice(doc, jn_initializer(m)->start, jn_initializer(m)->end), 30);
                outline_add_d(o, kn, &d, JS_LSP_SYM_ENUM_MEMBER, m, k, me);
            }
            return;
        }
        case JSN_TSModuleDeclaration: {
            const JsNode *id = jn_id(s);
            if (!id) return;
            Str name = STR_INIT;
            if (id->type == JSN_Literal)
                str_append(&name, slice(doc, id->start, id->end));
            else
                append_one_line(&name, slice(doc, id->start, id->end), 60);
            const bool global = sv_eq_cstr(s->kind, "global");
            const int me = outline_add(o, V(&name),
                                       C(global ? "global" : sv_eq_cstr(s->kind, "module") ? "module" : "namespace"),
                                       id->type == JSN_Literal || global ? JS_LSP_SYM_MODULE : JS_LSP_SYM_NAMESPACE,
                                       s, id, parent);
            str_free(&name);
            const JsNode *b = jn_body(s);
            while (b && b->type == JSN_TSModuleDeclaration) b = jn_body(b);
            if (b && b->type == JSN_TSModuleBlock && depth < 8) outline_statements(o, &jn_body_list(b), me, 0);
            return;
        }
        case JSN_TSDeclareFunction:
            if (jn_id(s)) {
                Str d = STR_INIT;
                append_type_params_text(&d, doc, s);
                append_params_text(&d, doc, s);
                append_return_text(&d, doc, s);
                outline_add_d(o, jn_id(s)->str, &d, JS_LSP_SYM_FUNCTION, s, jn_id(s), parent);
            }
            return;
        default:
            return;
    }
}

static void outline_function_body(Outline *o, const JsNode *fn, int parent, int depth) {
    if (depth > 8 || !fn) return;
    const JsNode *b = jn_body(fn);
    if (b && b->type == JSN_BlockStatement) outline_statements(o, &jn_body_list(b), parent, depth + 1);
}

static void outline_class(Outline *o, const JsNode *cls, StrView name, const JsNode *whole, const JsNode *sel,
                          int parent, int depth);

static void outline_value(Outline *o, StrView name, const JsNode *whole, const JsNode *sel, const JsNode *v,
                          bool constant, int parent, int depth) {
    const JsLspDoc *doc = o->doc;
    const StrView none = sv_make(NULL, 0);
    if (v && is_function(v)) {
        Str d = params_text(doc, v);
        const int me = outline_add_d(o, name, &d, JS_LSP_SYM_FUNCTION, whole, sel, parent);
        outline_function_body(o, v, me, depth);
    } else if (v && v->type == JSN_ClassExpression) {
        outline_class(o, v, name, whole, sel, parent, depth);
    } else if (v && v->type == JSN_ObjectExpression && depth < 3) {
        const int me =
            outline_add(o, name, none, constant ? JS_LSP_SYM_CONSTANT : JS_LSP_SYM_VARIABLE, whole, sel, parent);
        for (uint32_t i = 0; i < jn_properties(v).count; i++) {
            const JsNode *p = jn_properties(v).items[i];
            if (!p || p->type != JSN_Property || jn_has(p, JS_FLAG_COMPUTED) || !jn_key(p)) continue;
            const JsNode *k = jn_key(p);
            const StrView kn = k->type == JSN_Identifier ? k->str
                               : k->type == JSN_Literal  ? (k->str2.len == 0 ? k->str : k->str2)
                                                         : none;
            if (kn.len == 0) continue;
            if (is_function(jn_value(p))) {
                Str d = params_text(doc, jn_value(p));
                const int m = outline_add_d(o, kn, &d, JS_LSP_SYM_METHOD, p, k, me);
                outline_function_body(o, jn_value(p), m, depth + 1);
            } else if (jn_value(p) && jn_value(p)->type == JSN_ObjectExpression) {
                // kn may point into the tree, which outlives this call.
                outline_value(o, kn, p, k, jn_value(p), false, me, depth + 1);
            } else {
                outline_add(o, kn, none, JS_LSP_SYM_PROPERTY, p, k, me);
            }
        }
    } else {
        outline_add(o, name, none, constant ? JS_LSP_SYM_CONSTANT : JS_LSP_SYM_VARIABLE, whole, sel, parent);
    }
}

static void outline_class(Outline *o, const JsNode *cls, StrView name, const JsNode *whole, const JsNode *sel,
                          int parent, int depth) {
    const JsLspDoc *doc = o->doc;
    Str detail = STR_INIT;
    if (jn_superClass(cls)) {
        str_append_cstr(&detail, "extends ");
        append_one_line(&detail, slice(doc, jn_superClass(cls)->start, jn_superClass(cls)->end), 40);
    }
    const int me = outline_add_d(o, name, &detail, JS_LSP_SYM_CLASS, whole, sel, parent);
    if (!jn_body(cls)) return;
    const JsNodeList *list = &jn_body_list(jn_body(cls));
    for (uint32_t i = 0; i < list->count; i++) {
        const JsNode *m = list->items[i];
        if (!m || !jn_key(m)) continue;
        const JsNode *k = jn_key(m);
        Str kn = key_text(doc, m, k, true);
        if (jn_has(m, JS_FLAG_STATIC)) str_insert(&kn, 0, C("static "));
        // TypeScript: an overload signature is listed by its implementation.
        if (jn_value(m) && jn_value(m)->type == JSN_TSEmptyBodyFunctionExpression) {
            bool has_impl = false;
            for (uint32_t j = 0; j < list->count; j++) {
                const JsNode *x = list->items[j];
                if (x && x != m && x->type == JSN_MethodDefinition && jn_key(x) && jn_value(x) &&
                    jn_value(x)->type != JSN_TSEmptyBodyFunctionExpression && sv_eq(jn_key(x)->str, k->str))
                    has_impl = true;
            }
            if (has_impl) {
                str_free(&kn);
                continue;
            }
        }
        if (m->type == JSN_MethodDefinition && sv_eq_cstr(m->kind, "constructor") && jn_value(m)) {
            // `constructor(private x: T)`: the parameter properties are fields.
            const JsNodeList *ps = &jn_params(jn_value(m));
            for (uint32_t j = 0; j < ps->count; j++) {
                const JsNode *pp = ps->items[j];
                if (!pp || pp->type != JSN_TSParameterProperty) continue;
                const JsNode *id = jn_parameter(pp);
                if (id && id->type == JSN_AssignmentPattern) id = jn_left(id);
                if (id && id->type == JSN_Identifier) {
                    Str d = annotation_text(doc, id);
                    outline_add_d(o, id->str, &d, JS_LSP_SYM_FIELD, pp, id, me);
                }
            }
        }
        if (m->type == JSN_TSAbstractMethodDefinition) {
            Str d = params_text(doc, jn_value(m));
            append_return_text(&d, doc, jn_value(m));
            outline_add_d(o, V(&kn), &d, JS_LSP_SYM_METHOD, m, k, me);
        } else if (m->type == JSN_TSAbstractPropertyDefinition || m->type == JSN_AccessorProperty ||
                   m->type == JSN_TSAbstractAccessorProperty) {
            Str d = annotation_text(doc, m);
            outline_add_d(o, V(&kn), &d, JS_LSP_SYM_FIELD, m, k, me);
        } else if (m->type == JSN_MethodDefinition) {
            const JsLspSymKind kind = sv_eq_cstr(m->kind, "constructor") ? JS_LSP_SYM_CONSTRUCTOR
                                      : (sv_eq_cstr(m->kind, "get") || sv_eq_cstr(m->kind, "set")) ? JS_LSP_SYM_PROPERTY
                                                                                                   : JS_LSP_SYM_METHOD;
            Str d = STR_INIT;
            if (sv_eq_cstr(m->kind, "get")) {
                str_append_cstr(&d, "get");
            } else if (sv_eq_cstr(m->kind, "set")) {
                str_append_cstr(&d, "set");
            } else {
                append_params_text(&d, doc, jn_value(m));
                append_return_text(&d, doc, jn_value(m));
            }
            const int mm = outline_add_d(o, V(&kn), &d, kind, m, k, me);
            outline_function_body(o, jn_value(m), mm, depth + 1);
        } else if (m->type == JSN_PropertyDefinition) {
            if (is_function(jn_value(m))) {
                Str d = params_text(doc, jn_value(m));
                const int mm = outline_add_d(o, V(&kn), &d, JS_LSP_SYM_METHOD, m, k, me);
                outline_function_body(o, jn_value(m), mm, depth + 1);
            } else {
                Str d = annotation_text(doc, m);
                outline_add_d(o, V(&kn), &d, JS_LSP_SYM_FIELD, m, k, me);
            }
        }
        str_free(&kn);
    }
}

// a.b.c / this.a as written ("" for anything else), appended to `out`; false when "".
static bool outline_chain(const JsNode *n, Str *out) {
    if (!n) return false;
    if (n->type == JSN_Identifier) {
        str_append(out, n->str);
        return n->str.len != 0;
    }
    if (n->type == JSN_ThisExpression) {
        str_append_cstr(out, "this");
        return true;
    }
    if (n->type == JSN_MemberExpression && !jn_has(n, JS_FLAG_COMPUTED) && jn_property(n)) {
        const size_t mark = out->len;
        if (!outline_chain(jn_object(n), out)) {
            str_truncate(out, mark);
            return false;
        }
        str_push(out, '.');
        str_append(out, jn_property(n)->str);
        return true;
    }
    return false;
}

static void outline_statement(Outline *o, const JsNode *s, int parent, int depth) {
    if (!s) return;
    const JsLspDoc *doc = o->doc;
    switch (s->type) {
        case JSN_ExportNamedDeclaration:
        case JSN_ExportDefaultDeclaration: {
            const JsNode *d = jn_declaration(s);
            if (!d) return;
            if (d->type == JSN_TSInterfaceDeclaration || d->type == JSN_TSTypeAliasDeclaration ||
                d->type == JSN_TSEnumDeclaration || d->type == JSN_TSModuleDeclaration ||
                d->type == JSN_TSDeclareFunction) {
                outline_ts_declaration(o, d, parent, depth);
                return;
            }
            if (d->type == JSN_FunctionDeclaration || d->type == JSN_ClassDeclaration ||
                d->type == JSN_VariableDeclaration) {
                if (!jn_id(d) && s->type == JSN_ExportDefaultDeclaration) {
                    if (d->type == JSN_FunctionDeclaration) {
                        Str pd = params_text(doc, d);
                        const int me = outline_add_d(o, C("default"), &pd, JS_LSP_SYM_FUNCTION, s, s, parent);
                        outline_function_body(o, d, me, depth);
                    } else if (d->type == JSN_ClassDeclaration) {
                        outline_class(o, d, C("default"), s, s, parent, depth);
                    }
                    return;
                }
                outline_statement(o, d, parent, depth);
            } else if (s->type == JSN_ExportDefaultDeclaration) {
                outline_value(o, C("default"), s, s, d, true, parent, depth);
            }
            return;
        }
        case JSN_TSInterfaceDeclaration:
        case JSN_TSTypeAliasDeclaration:
        case JSN_TSEnumDeclaration:
        case JSN_TSModuleDeclaration:
        case JSN_TSDeclareFunction:
            outline_ts_declaration(o, s, parent, depth);
            return;
        case JSN_FunctionDeclaration:
            if (jn_id(s)) {
                Str d = STR_INIT;
                append_type_params_text(&d, doc, s);
                append_params_text(&d, doc, s);
                append_return_text(&d, doc, s);
                const int me = outline_add_d(o, jn_id(s)->str, &d, JS_LSP_SYM_FUNCTION, s, jn_id(s), parent);
                outline_function_body(o, s, me, depth);
            }
            return;
        case JSN_ClassDeclaration:
            if (jn_id(s)) outline_class(o, s, jn_id(s)->str, s, jn_id(s), parent, depth);
            return;
        case JSN_VariableDeclaration:
            for (uint32_t i = 0; i < jn_declarations(s).count; i++) {
                const JsNode *d = jn_declarations(s).items[i];
                if (!d || !jn_id(d)) continue;
                if (jn_id(d)->type == JSN_Identifier) {
                    // Inside functions only the ones holding functions/classes: locals are noise.
                    if (depth > 0 && !(is_function(jn_init(d)) || (jn_init(d) && jn_init(d)->type == JSN_ClassExpression)))
                        continue;
                    outline_value(o, jn_id(d)->str, jn_declarations(s).count == 1 ? s : d, jn_id(d), jn_init(d),
                                  sv_eq_cstr(s->kind, "const"), parent, depth);
                }
            }
            return;
        case JSN_ExpressionStatement: {
            const JsNode *e = jn_expression(s);
            if (!e) return;
            if (e->type == JSN_AssignmentExpression && sv_eq_cstr(e->op, "=") &&
                jn_left(e)->type == JSN_MemberExpression) {
                Str name = STR_INIT;
                outline_chain(jn_left(e), &name);
                if (name.len == 0 || sv_starts_with(V(&name), C("this."))) {
                    str_free(&name);
                    return;
                }
                const JsNode *r = jn_right(e);
                if (depth == 0 || is_function(r)) {
                    if (is_function(r) || (r && (r->type == JSN_ObjectExpression || r->type == JSN_ClassExpression)))
                        outline_value(o, V(&name), s, jn_left(e), r, false, parent, depth);
                }
                str_free(&name);
                return;
            }
            // describe('x', () => { it('y', ...) })
            if (e->type == JSN_CallExpression && jn_callee(e) && jn_callee(e)->type == JSN_Identifier &&
                jn_arguments(e).count >= 2 && jn_arguments(e).items[0] &&
                jn_arguments(e).items[0]->type == JSN_Literal && jn_arguments(e).items[0]->lit == JS_LIT_STRING) {
                const StrView c = jn_callee(e)->str;
                const bool group = sv_eq_cstr(c, "describe") || sv_eq_cstr(c, "suite") || sv_eq_cstr(c, "context");
                const bool test = sv_eq_cstr(c, "it") || sv_eq_cstr(c, "test") || sv_eq_cstr(c, "specify");
                if (!group && !test) return;
                const JsNode *fn = jn_arguments(e).items[1];
                const int me = outline_add(o, jn_arguments(e).items[0]->str2, c,
                                           group ? JS_LSP_SYM_NAMESPACE : JS_LSP_SYM_METHOD, s,
                                           jn_arguments(e).items[0], parent);
                if (group && is_function(fn)) outline_function_body(o, fn, me, depth);
            }
            return;
        }
        default:
            return;
    }
}

void js_lsp_syms_free(JsLspSymArray *a) {
    for (size_t i = 0; i < a->len; i++) {
        str_free(&a->items[i].name);
        str_free(&a->items[i].detail);
    }
    array_free(a);
}

void js_lsp_symbols(const JsLspDoc *doc, JsLspSymArray *out) {
    Outline o;
    o.doc = doc;
    o.out = out;
    o.base = out->len;
    if (doc->parse.program) outline_statements(&o, &jn_body_list(doc->parse.program), -1, 0);
}

// ---- folding ---------------------------------------------------------------------------------------------------

typedef struct Folds {
    const JsLspDoc *doc;
    JsLspFoldRangeArray *out;
    IntMap seen;
} Folds;

static bool fold_seen(Folds *f, int line) {
    bool added = false;
    intmap_put(&f->seen, (uint64_t)(int64_t)line, &added);
    return !added;
}

static void fold_push(Folds *f, int a, int b, const char *kind) {
    JsLspFoldRange r;
    r.start_line = a;
    r.end_line = b;
    r.kind = kind;
    array_push(f->out, r);
}

static void fold(Folds *f, uint32_t a, uint32_t b, const char *kind, bool keep_last) {
    const int la = jslsp_line_of(f->doc, a), lb = jslsp_line_of(f->doc, b);
    const int end = keep_last ? lb - 1 : lb;
    if (end <= la) return;
    if (fold_seen(f, la)) return;
    fold_push(f, la, end, kind);
}

static int cmp_folds(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = ((const JsLspFoldRange *)a)->start_line, y = ((const JsLspFoldRange *)b)->start_line;
    return x < y ? -1 : x > y ? 1 : 0;
}

void js_lsp_folds(const JsLspDoc *doc, JsLspFoldRangeArray *out) {
    Folds f;
    f.doc = doc;
    f.out = out;
    intmap_init(&f.seen, 1);
    const size_t base = out->len;
    if (doc->parse.program) {
        // Runs of imports.
        const JsNodeList *body = &jn_body_list(doc->parse.program);
        for (uint32_t i = 0; i < body->count;) {
            if (!body->items[i] || body->items[i]->type != JSN_ImportDeclaration) {
                i++;
                continue;
            }
            uint32_t j = i;
            while (j + 1 < body->count && body->items[j + 1] && body->items[j + 1]->type == JSN_ImportDeclaration) j++;
            if (j > i) fold(&f, body->items[i]->start, body->items[j]->end, "imports", false);
            i = j + 1;
        }
        NodeList stack = ARRAY_INIT, order = ARRAY_INIT;
        JsNodePtrArray kids = ARRAY_INIT;
        array_push(&stack, doc->parse.program);
        while (stack.len) {
            const JsNode *n = array_pop(&stack);
            array_push(&order, n);
            js_collect_children(n, &kids);
            for (size_t k = kids.len; k-- > 0;) array_push(&stack, (const JsNode *)kids.items[k]);
        }
        const char *t = str_cstr(&doc->text);
        for (size_t q = 0; q < order.len; q++) {
            const JsNode *n = order.items[q];
            switch (n->type) {
                case JSN_BlockStatement:
                case JSN_ClassBody:
                case JSN_ObjectExpression:
                case JSN_ObjectPattern:
                case JSN_ArrayExpression:
                case JSN_ArrayPattern:
                case JSN_StaticBlock:
                case JSN_JSXElement:
                case JSN_JSXFragment:
                case JSN_TSInterfaceBody:
                case JSN_TSTypeLiteral:
                case JSN_TSModuleBlock:
                case JSN_TSEnumBody:
                case JSN_TSMappedType:
                    fold(&f, n->start, n->end - 1, "", true);
                    break;
                case JSN_SwitchStatement:
                case JSN_SwitchCase:
                    fold(&f, n->start, n->end - 1, "", n->type == JSN_SwitchStatement);
                    break;
                case JSN_TemplateLiteral:
                    fold(&f, n->start, n->end - 1, "", false);
                    break;
                case JSN_CallExpression:
                case JSN_NewExpression:
                    if (jn_arguments(n).count && n->end > 0 && t[n->end - 1] == ')') {
                        const JsNode *callee = jn_callee(n);
                        fold(&f, callee ? callee->end : n->start, n->end - 1, "", true);
                    }
                    break;
                default:
                    break;
            }
        }
        array_free(&kids);
        array_free(&stack);
        array_free(&order);
    }
    const JsCommentArray *cs = &doc->parse.comments;
    for (size_t k = 0; k < cs->len;) {
        if (cs->items[k].block) {
            const int la = jslsp_line_of(doc, cs->items[k].start), lb = jslsp_line_of(doc, cs->items[k].end);
            if (lb > la && !fold_seen(&f, la)) fold_push(&f, la, lb, "comment");
            k++;
            continue;
        }
        size_t j = k;
        const int la = jslsp_line_of(doc, cs->items[k].start);
        int prev = la;
        while (j + 1 < cs->len && !cs->items[j + 1].block) {
            const int l2 = jslsp_line_of(doc, cs->items[j + 1].start);
            if (l2 != prev + 1) break;
            prev = l2;
            j++;
        }
        if (prev > la && !fold_seen(&f, la)) fold_push(&f, la, prev, "comment");
        k = j + 1;
    }
    sort_like_std(out->items + base, out->len - base, sizeof *out->items, cmp_folds, NULL);
    intmap_free(&f.seen);
}
