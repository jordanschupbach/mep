// TypeScript declaration files for mep-js-lsp: see js_lsp_dts.h.
#include "js_lsp_dts.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/mem.h"
#include "base/sort.h"
#include "js_lsp_internal.h"
#include "json.h"

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static StrView trim_view(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && is_space(s.ptr[a])) a++;
    while (b > a && is_space(s.ptr[b - 1])) b--;
    return sv_make(s.ptr + a, b - a);
}

// `*s` trimmed in place.
static void trim_str(Str *s) {
    const StrView t = trim_view(str_view(s));
    const size_t a = (size_t)(t.ptr - str_cstr(s));
    str_truncate(s, a + t.len);
    str_erase(s, 0, a);
}

// Whitespace runs (line breaks included) as one space.
static Str one_line(StrView s) {
    Str out = STR_INIT;
    bool space = false;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        if (is_space(c)) {
            space = out.len != 0;
            continue;
        }
        if (space) str_push(&out, ' ');
        space = false;
        str_push(&out, c);
    }
    return out;
}

static bool ends_with(StrView s, const char *suffix) { return sv_ends_with(s, sv_from_cstr(suffix)); }

// ---- the model ---------------------------------------------------------------------------------------------------

static void sig_free(JsDtsSignature *s) {
    str_free(&s->type_params);
    str_free(&s->params);
    str_free(&s->ret);
    str_free(&s->doc);
}

static void sigs_free(JsDtsSignatureArray *a) {
    for (size_t i = 0; i < a->len; i++) sig_free(&a->items[i]);
    array_free(a);
}

static void member_free(JsDtsMember *m) {
    str_free(&m->name);
    str_free(&m->access);
    str_free(&m->type);
    sigs_free(&m->sigs);
    str_free(&m->doc);
}

static void scope_free(JsDtsScope *s);

static void decl_free(JsDtsDecl *d) {
    str_free(&d->name);
    str_free(&d->doc);
    str_free(&d->var_kind);
    str_free(&d->type_params);
    strlist_free(&d->bases);
    sigs_free(&d->sigs);
    for (size_t i = 0; i < d->members.len; i++) member_free(&d->members.items[i]);
    array_free(&d->members);
    str_free(&d->type);
    if (d->ns) {
        scope_free(d->ns);
        free(d->ns);
    }
}

static void scope_init(JsDtsScope *s, const JsDtsScope *parent) {
    s->parent = parent;
    strmap_init(&s->decls, sizeof(JsDtsDecl *));
    strmap_init(&s->exports, sizeof(Str));
    s->explicit_exports = false;
}

static JsDtsScope *scope_new(const JsDtsScope *parent) {
    JsDtsScope *s = (JsDtsScope *)xcalloc(1, sizeof *s);
    scope_init(s, parent);
    return s;
}

static void scope_free(JsDtsScope *s) {
    for (size_t i = 0; i < strmap_len(&s->decls); i++) {
        JsDtsDecl *d = *(JsDtsDecl **)strmap_value_at(&s->decls, i);
        decl_free(d);
        free(d);
    }
    strmap_free(&s->decls);
    for (size_t i = 0; i < strmap_len(&s->exports); i++) str_free((Str *)strmap_value_at(&s->exports, i));
    strmap_free(&s->exports);
}

// exports[name] = local (std::map assignment).
static void set_export(JsDtsScope *s, StrView name, StrView local) { str_set((Str *)strmap_put(&s->exports, name, NULL), local); }

// ---- reading a declaration file -------------------------------------------------------------------------------

typedef ARRAY(StrView) NameArray;

typedef struct Reader {
    JsDtsModule *m;
    StrView text;
    const JsParseResult *parse;
    uint32_t last_off;
    int last_line;
} Reader;

static void statements(Reader *r, const JsNodeList *body, JsDtsScope *scope);

static Str slice(const Reader *r, const JsNode *n) {
    if (!n || n->end <= n->start || n->end > r->text.len) return (Str)STR_INIT;
    return one_line(sv_make(r->text.ptr + n->start, n->end - n->start));
}

static int line_of(Reader *r, uint32_t off) {
    // Only for a declaration's first sighting: a linear count from the previous one.
    if (off < r->last_off) {
        r->last_off = 0;
        r->last_line = 0;
    }
    for (uint32_t i = r->last_off; i < off && i < r->text.len; i++) {
        if (r->text.ptr[i] == '\n') r->last_line++;
    }
    r->last_off = off;
    return r->last_line;
}

// The `/** ... */` directly above (at most one line break between), as markdown.
static Str doc_before(const Reader *r, uint32_t start) {
    const JsCommentArray *cs = &r->parse->comments;
    // lower_bound: the first comment whose end is past `start`.
    size_t lo = 0, hi = cs->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (cs->items[mid].end <= start) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) return (Str)STR_INIT;
    const JsComment *c = &cs->items[lo - 1];
    int newlines = 0;
    for (uint32_t i = c->end; i < start && i < r->text.len; i++) {
        if (r->text.ptr[i] == '\n') newlines++;
        if (!is_space(r->text.ptr[i])) return (Str)STR_INIT;
    }
    if (newlines > 1 || !c->block || c->value.len == 0 || c->value.ptr[0] != '*') return (Str)STR_INIT;
    Str md = jslsp_jsdoc_markdown(sv_tail(c->value, 1));
    trim_str(&md);
    return md;
}

static StrView name_of(const JsNode *k) {
    if (!k) return sv_make("", 0);
    if (k->type == JSN_Identifier) return k->str;
    if (k->type == JSN_Literal && k->lit == JS_LIT_STRING) return k->str2;
    if (k->type == JSN_Literal && k->lit == JS_LIT_NUMBER) return k->str;
    return sv_make("", 0);
}

// A `: T` annotation's type as written: from the source after the colon, not the type node's
// range, which leaves out parentheses (`: ((a: number) => number)`).
static Str annotation_text(const Reader *r, const JsNode *a) {
    if (!a) return (Str)STR_INIT;
    if (a->type != JSN_TSTypeAnnotation) return slice(r, a);
    Str t = slice(r, a);
    if (t.len && t.ptr[0] == ':') {
        str_erase(&t, 0, 1);
        trim_str(&t);
    } else if (jn_typeAnnotation(a)) {
        str_free(&t);
        t = slice(r, jn_typeAnnotation(a));
    }
    // A trailing `)` of the annotation's own parentheses past the type node's end.
    const JsNode *inner = jn_typeAnnotation(a);
    if (inner) {
        int depth = 0;
        for (size_t k = 0; k < t.len; k++) depth += t.ptr[k] == '(' ? 1 : t.ptr[k] == ')' ? -1 : 0;
        uint32_t i = a->end > inner->end ? a->end : inner->end;
        while (depth > 0 && i < r->text.len) {
            const char c = r->text.ptr[i++];
            if (c == ')') {
                str_push(&t, ')');
                depth--;
            } else if (!is_space(c)) {
                break;
            }
        }
    }
    return t;
}

static Str type_of(const Reader *r, const JsNode *annotated) {
    return annotated ? annotation_text(r, jn_typeAnnotation(annotated)) : (Str)STR_INIT;
}

// A function, method or signature's `<T>(params): R`, `params` scanned from `from` (just after
// the name) to its matching ')'.
static JsDtsSignature signature(const Reader *r, const JsNode *fn, uint32_t from, uint32_t doc_at) {
    JsDtsSignature s;
    memset(&s, 0, sizeof s);
    const JsNode *tp = jn_typeParameters(fn);
    if (tp) {
        s.type_params = slice(r, tp);
        if (tp->end > from) from = tp->end;
    }
    const size_t open = sv_find_char(r->text, '(', from);
    if (open != SV_NPOS && open < fn->end) {
        int depth = 0;
        size_t close = open;
        for (; close < fn->end && close < r->text.len; close++) {
            const char c = r->text.ptr[close];
            if (c == '(' || c == '[' || c == '{') depth++;
            if (c == ')' || c == ']' || c == '}') {
                if (--depth == 0) break;
            }
        }
        s.params = one_line(sv_sub(r->text, open, close + 1 - open));
    } else {
        s.params = str_from_cstr("()");
    }
    s.ret = annotation_text(r, jn_returnType(fn));
    s.doc = doc_before(r, doc_at);
    return s;
}

static JsDtsDecl *get_decl(Reader *r, JsDtsScope *scope, StrView name, JsDtsDeclKind kind, uint32_t start,
                           bool *fresh) {
    bool added = false;
    JsDtsDecl **slot = (JsDtsDecl **)strmap_put(&scope->decls, name, &added);
    *fresh = added;
    if (added) {
        JsDtsDecl *d = (JsDtsDecl *)xcalloc(1, sizeof *d);
        d->name = str_from(name);
        d->kind = (int)kind;
        d->scope = scope;
        d->line = line_of(r, start);
        *slot = d;
    }
    return *slot;
}

// Takes `doc` (freed either way) when the declaration has none yet.
static void take_doc(JsDtsDecl *d, Str *doc) {
    if (d->doc.len == 0) {
        str_free(&d->doc);
        d->doc = *doc;
        *doc = (Str)STR_INIT;
    }
    str_free(doc);
}

static JsDtsMember *member_slot(JsDtsMemberArray *ms, StrView name, bool is_static, JsDtsMemberKind kind) {
    for (size_t i = 0; i < ms->len; i++) {
        JsDtsMember *m = &ms->items[i];
        if (sv_eq(str_view(&m->name), name) && m->is_static == is_static && m->kind == (int)kind) return m;
    }
    JsDtsMember *m = array_push_zeroed(ms, 1);
    m->name = str_from(name);
    m->is_static = is_static;
    m->kind = (int)kind;
    return m;
}

static void set_str(Str *dst, Str *src) {
    str_free(dst);
    *dst = *src;
    *src = (Str)STR_INIT;
}

static void class_body(const Reader *r, const JsNode *body, JsDtsDecl *d) {
    if (!body) return;
    const JsNodeList *list = &jn_body_list(body);
    for (uint32_t k = 0; k < list->count; k++) {
        const JsNode *m = list->items[k];
        if (!m || jn_has(m, JS_FLAG_COMPUTED)) continue;
        const StrView name = name_of(jn_key(m));
        const bool is_static = jn_has(m, JS_FLAG_STATIC);
        if (m->type == JSN_MethodDefinition || m->type == JSN_TSAbstractMethodDefinition) {
            const JsNode *fn = jn_value(m);
            if (!fn) continue;
            JsDtsSignature sig = signature(r, fn, jn_key(m) ? jn_key(m)->end : fn->start, m->start);
            if (sv_eq_cstr(m->kind, "constructor")) {
                str_clear(&sig.ret);
                if (sv_eq_cstr(m->accessibility, "private")) {
                    sig_free(&sig);
                    continue;
                }
                array_push(&d->sigs, sig);
                continue;
            }
            if (name.len == 0) {
                sig_free(&sig);
                continue;
            }
            if (sv_eq_cstr(m->kind, "get") || sv_eq_cstr(m->kind, "set")) {
                JsDtsMember *p = member_slot(&d->members, name, is_static, JS_DTS_PROPERTY);
                if (sv_eq_cstr(m->kind, "get")) str_set(&p->type, str_view(&sig.ret));
                if (p->doc.len == 0) str_set(&p->doc, str_view(&sig.doc));
                str_set(&p->access, m->accessibility);
                sig_free(&sig);
                continue;
            }
            JsDtsMember *mm = member_slot(&d->members, name, is_static, JS_DTS_METHOD);
            array_push(&mm->sigs, sig);
            str_set(&mm->access, m->accessibility);
            mm->abstract_ = m->type == JSN_TSAbstractMethodDefinition;
            mm->optional = jn_has_ts(m, JS_TS_OPTIONAL);
            continue;
        }
        if (m->type == JSN_PropertyDefinition || m->type == JSN_TSAbstractPropertyDefinition ||
            m->type == JSN_AccessorProperty) {
            if (name.len == 0) continue;
            JsDtsMember *p = member_slot(&d->members, name, is_static, JS_DTS_PROPERTY);
            Str t = type_of(r, m);
            set_str(&p->type, &t);
            p->readonly = jn_has_ts(m, JS_TS_READONLY);
            p->optional = jn_has_ts(m, JS_TS_OPTIONAL);
            str_set(&p->access, m->accessibility);
            p->abstract_ = m->type == JSN_TSAbstractPropertyDefinition;
            if (p->doc.len == 0) {
                Str doc = doc_before(r, m->start);
                set_str(&p->doc, &doc);
            }
        }
    }
}

static void interface_body(const Reader *r, const JsNode *body, JsDtsDecl *d) {
    if (!body) return;
    const JsNodeList *list = &jn_body_list(body);
    for (uint32_t k = 0; k < list->count; k++) {
        const JsNode *m = list->items[k];
        if (!m) continue;
        if (m->type == JSN_TSConstructSignatureDeclaration) {
            JsDtsSignature sig = signature(r, m, m->start, m->start);
            str_clear(&sig.ret);
            array_push(&d->sigs, sig);
            continue;
        }
        if (jn_has(m, JS_FLAG_COMPUTED)) continue;
        const StrView name = name_of(jn_key(m));
        if (name.len == 0) continue;
        if (m->type == JSN_TSMethodSignature && sv_eq_cstr(m->kind, "method")) {
            JsDtsMember *mm = member_slot(&d->members, name, false, JS_DTS_METHOD);
            const JsDtsSignature sig = signature(r, m, jn_key(m)->end, m->start);
            array_push(&mm->sigs, sig);
            mm->optional = jn_has_ts(m, JS_TS_OPTIONAL);
        } else if (m->type == JSN_TSMethodSignature) {  // get / set
            JsDtsMember *p = member_slot(&d->members, name, false, JS_DTS_PROPERTY);
            JsDtsSignature sig = signature(r, m, jn_key(m)->end, m->start);
            if (sv_eq_cstr(m->kind, "get")) str_set(&p->type, str_view(&sig.ret));
            if (p->doc.len == 0) str_set(&p->doc, str_view(&sig.doc));
            sig_free(&sig);
        } else if (m->type == JSN_TSPropertySignature) {
            JsDtsMember *p = member_slot(&d->members, name, false, JS_DTS_PROPERTY);
            Str t = type_of(r, m);
            set_str(&p->type, &t);
            p->readonly = jn_has_ts(m, JS_TS_READONLY);
            p->optional = jn_has_ts(m, JS_TS_OPTIONAL);
            if (p->doc.len == 0) {
                Str doc = doc_before(r, m->start);
                set_str(&p->doc, &doc);
            }
        }
    }
}

// Declares what `n` declares in `scope` (its JSDoc is above `anchor`, the statement holding it);
// appends the names (views into the tree or the scope's keys) to `names`.
static void declare(Reader *r, const JsNode *n, const JsNode *anchor, JsDtsScope *scope, NameArray *names) {
    bool fresh = false;
    switch (n->type) {
        case JSN_TSDeclareFunction:
        case JSN_FunctionDeclaration: {
            const StrView name = jn_id(n) ? jn_id(n)->str : SV_LIT("default");
            JsDtsDecl *d = get_decl(r, scope, name, JS_DTS_FUNCTION, anchor->start, &fresh);
            if (d->kind == JS_DTS_NAMESPACE) d->kind = JS_DTS_FUNCTION;
            const JsDtsSignature sig = signature(r, n, jn_id(n) ? jn_id(n)->end : n->start, anchor->start);
            array_push(&d->sigs, sig);
            if (d->doc.len == 0) str_set(&d->doc, str_view(&array_last(&d->sigs).doc));
            array_push(names, name);
            break;
        }
        case JSN_ClassDeclaration: {
            const StrView name = jn_id(n) ? jn_id(n)->str : SV_LIT("default");
            JsDtsDecl *d = get_decl(r, scope, name, JS_DTS_CLASS, anchor->start, &fresh);
            d->kind = JS_DTS_CLASS;  // over a merged interface or namespace
            d->abstract_ = jn_has_ts(n, JS_TS_ABSTRACT);
            if (jn_typeParameters(n)) {
                Str tp = slice(r, jn_typeParameters(n));
                set_str(&d->type_params, &tp);
            }
            if (jn_superClass(n)) {
                Str base = slice(r, jn_superClass(n));
                array_insert(&d->bases, 0, base);
            }
            Str doc = doc_before(r, anchor->start);
            take_doc(d, &doc);
            class_body(r, jn_body(n), d);
            array_push(names, name);
            break;
        }
        case JSN_TSInterfaceDeclaration: {
            if (!jn_id(n)) break;
            const StrView name = jn_id(n)->str;
            JsDtsDecl *d = get_decl(r, scope, name, JS_DTS_INTERFACE, anchor->start, &fresh);
            if (jn_typeParameters(n) && d->type_params.len == 0) {
                Str tp = slice(r, jn_typeParameters(n));
                set_str(&d->type_params, &tp);
            }
            const JsNodeList *ext = &jn_extends_list(n);
            for (uint32_t k = 0; k < ext->count; k++) {
                const JsNode *h = ext->items[k];
                if (!h) continue;
                Str b = slice(r, h);
                strlist_push(&d->bases, str_view(&b));
                str_free(&b);
            }
            Str doc = doc_before(r, anchor->start);
            take_doc(d, &doc);
            interface_body(r, jn_body(n), d);
            array_push(names, name);
            break;
        }
        case JSN_TSEnumDeclaration: {
            if (!jn_id(n)) break;
            const StrView name = jn_id(n)->str;
            JsDtsDecl *d = get_decl(r, scope, name, JS_DTS_ENUM, anchor->start, &fresh);
            d->kind = JS_DTS_ENUM;
            d->const_enum = jn_has_ts(n, JS_TS_CONST);
            Str doc = doc_before(r, anchor->start);
            take_doc(d, &doc);
            const JsNode *body = jn_body(n);
            if (body) {
                const JsNodeList *ms = &jn_members(body);
                for (uint32_t k = 0; k < ms->count; k++) {
                    const JsNode *em = ms->items[k];
                    if (!em) continue;
                    JsDtsMember *mm = member_slot(&d->members, name_of(jn_id(em)), false, JS_DTS_ENUM_MEMBER);
                    Str t = slice(r, jn_initializer(em));
                    set_str(&mm->type, &t);
                    Str md = doc_before(r, em->start);
                    set_str(&mm->doc, &md);
                }
            }
            array_push(names, name);
            break;
        }
        case JSN_VariableDeclaration: {
            const JsNodeList *ds = &jn_declarations(n);
            for (uint32_t k = 0; k < ds->count; k++) {
                const JsNode *vd = ds->items[k];
                if (!vd || !jn_id(vd) || jn_id(vd)->type != JSN_Identifier) continue;
                const StrView name = jn_id(vd)->str;
                JsDtsDecl *d = get_decl(r, scope, name, JS_DTS_VARIABLE, anchor->start, &fresh);
                str_set(&d->var_kind, n->kind);
                Str t = type_of(r, jn_id(vd));
                set_str(&d->type, &t);
                Str doc = doc_before(r, anchor->start);
                take_doc(d, &doc);
                array_push(names, name);
            }
            break;
        }
        case JSN_TSTypeAliasDeclaration: {
            if (!jn_id(n)) break;
            const StrView name = jn_id(n)->str;
            JsDtsDecl *d = get_decl(r, scope, name, JS_DTS_TYPE_ALIAS, anchor->start, &fresh);
            if (fresh) {
                if (jn_typeParameters(n)) {
                    Str tp = slice(r, jn_typeParameters(n));
                    set_str(&d->type_params, &tp);
                }
                Str t = type_of(r, n);
                set_str(&d->type, &t);
            }
            Str doc = doc_before(r, anchor->start);
            take_doc(d, &doc);
            array_push(names, name);
            break;
        }
        case JSN_TSModuleDeclaration: {
            const JsNode *id = jn_id(n);
            if (!id || jn_has_ts(n, JS_TS_GLOBAL)) break;
            if (id->type == JSN_Literal) {
                // `declare module "name" { ... }`
                JsDtsScope **slot = (JsDtsScope **)strmap_put(&r->m->ambient, id->str2, NULL);
                if (!*slot) *slot = scope_new(&r->m->root);
                if (jn_body(n)) statements(r, &jn_body_list(jn_body(n)), *slot);
                break;
            }
            if (id->type != JSN_Identifier) break;  // `namespace a.b {}`: not followed
            const StrView name = id->str;
            JsDtsDecl *d = get_decl(r, scope, name, JS_DTS_NAMESPACE, anchor->start, &fresh);
            if (!d->ns) d->ns = scope_new(scope);
            Str doc = doc_before(r, anchor->start);
            take_doc(d, &doc);
            if (jn_body(n) && jn_body(n)->type == JSN_TSModuleBlock) statements(r, &jn_body_list(jn_body(n)), d->ns);
            array_push(names, name);
            break;
        }
        default:
            break;
    }
}

static void statements(Reader *r, const JsNodeList *body, JsDtsScope *scope) {
    for (uint32_t k = 0; k < body->count; k++) {
        const JsNode *st = body->items[k];
        if (!st) continue;
        switch (st->type) {
            case JSN_ExportNamedDeclaration:
                scope->explicit_exports = true;
                if (jn_declaration(st)) {
                    NameArray names = ARRAY_INIT;
                    declare(r, jn_declaration(st), st, scope, &names);
                    for (size_t i = 0; i < names.len; i++) set_export(scope, names.items[i], names.items[i]);
                    array_free(&names);
                } else if (!jn_source(st) && !jn_has_ts(st, JS_TS_TYPE_ONLY)) {
                    const JsNodeList *sps = &jn_specifiers(st);
                    for (uint32_t i = 0; i < sps->count; i++) {
                        const JsNode *sp = sps->items[i];
                        if (!sp) continue;
                        const StrView local = name_of(jn_local(sp));
                        const StrView exported = jn_exported(sp) ? name_of(jn_exported(sp)) : local;
                        if (local.len && exported.len) set_export(scope, exported, local);
                    }
                }
                break;
            case JSN_ExportDefaultDeclaration: {
                scope->explicit_exports = true;
                const JsNode *d = jn_declaration(st);
                if (!d) break;
                if (d->type == JSN_Identifier) {
                    set_export(scope, SV_LIT("default"), d->str);
                } else {
                    NameArray names = ARRAY_INIT;
                    declare(r, d, st, scope, &names);
                    if (names.len) set_export(scope, SV_LIT("default"), names.items[0]);
                    array_free(&names);
                }
                break;
            }
            case JSN_TSExportAssignment:
                scope->explicit_exports = true;
                if (jn_expression(st) && jn_expression(st)->type == JSN_Identifier)
                    set_export(scope, SV_LIT("export="), jn_expression(st)->str);
                break;
            case JSN_ExportAllDeclaration:
                scope->explicit_exports = true;  // another file's names: not followed
                break;
            default: {
                NameArray names = ARRAY_INIT;
                declare(r, st, st, scope, &names);
                array_free(&names);
                break;
            }
        }
    }
}

// ---- paths (std::filesystem::path's POSIX semantics, as the C++ used them) --------------------------------------

static bool is_sep(char c) {
#if defined(_WIN32)
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

// fs::path(p).is_absolute().
static bool path_absolute(StrView p) {
#if defined(_WIN32)
    if (p.len >= 3 && isalpha((unsigned char)p.ptr[0]) && p.ptr[1] == ':' && is_sep(p.ptr[2])) return true;
    return p.len >= 2 && is_sep(p.ptr[0]) && is_sep(p.ptr[1]);
#else
    return p.len && p.ptr[0] == '/';
#endif
}

// a / b: b if it is absolute, else a, a separator unless a is empty or ends in one, and b.
static Str path_div(StrView a, StrView b) {
    if (path_absolute(b)) return str_from(b);
    Str s = str_from(a);
    if (a.len && !is_sep(a.ptr[a.len - 1])) str_push(&s, '/');
    str_append(&s, b);
    return s;
}

static Str path_div_cstr(StrView a, const char *b) { return path_div(a, sv_from_cstr(b)); }

// fs::path::parent_path(): everything up to the end of the next-to-last element (the root
// directory counts as one, a trailing separator as an empty last one); the path itself when it
// has no relative part, "" when it has one element.
static StrView path_parent(StrView p) {
    size_t i = 0, count = 0, prev_end = 0, last_end = 0;
    if (p.len && is_sep(p.ptr[0])) {
        while (i < p.len && is_sep(p.ptr[i])) i++;
        count = 1;
        last_end = 1;
    }
    if (i >= p.len) return p;  // no relative path
    while (i < p.len) {
        size_t j = i;
        while (j < p.len && !is_sep(p.ptr[j])) j++;
        prev_end = last_end;
        last_end = j;
        count++;
        while (j < p.len && is_sep(p.ptr[j])) j++;
        if (j >= p.len && last_end < p.len) {  // a trailing separator: an empty last element
            prev_end = last_end;
            count++;
        }
        i = j;
    }
    return count < 2 ? sv_make(p.ptr, 0) : sv_make(p.ptr, prev_end);
}

// fs::path::filename().
static StrView path_filename(StrView p) {
    if (p.len == 0 || is_sep(p.ptr[p.len - 1])) return sv_make(p.ptr, 0);
    size_t i = p.len;
    while (i > 0 && !is_sep(p.ptr[i - 1])) i--;
    return sv_tail(p, i);
}

// fs::path::lexically_normal() (libstdc++'s algorithm over the path's elements).
static void path_normal(Str *path) {
    if (path->len == 0) return;
    const StrView p = str_view(path);
    bool abs = false, trailing = false;
    NameArray parts = ARRAY_INIT;
    size_t i = 0;
    if (is_sep(p.ptr[0])) {
        abs = true;
        while (i < p.len && is_sep(p.ptr[i])) i++;
        if (i >= p.len) return;  // only a root directory: libstdc++ keeps it as written ("//")
    }
    while (i < p.len) {
        size_t j = i;
        while (j < p.len && !is_sep(p.ptr[j])) j++;
        const StrView e = sv_make(p.ptr + i, j - i);
        bool end_sep = false;
        size_t k = j;
        while (k < p.len && is_sep(p.ptr[k])) k++;
        if (j < p.len && k >= p.len) end_sep = true;
        // Each element in turn; a trailing separator adds an empty one, handled like ".".
        for (int pass = 0; pass < (end_sep ? 2 : 1); pass++) {
            const StrView el = pass == 0 ? e : sv_make("", 0);
            const bool has_filename = parts.len && !trailing;
            if (sv_eq_cstr(el, "..")) {
                if (has_filename) {
                    if (!sv_eq_cstr(array_last(&parts), "..")) {
                        parts.len--;
                        trailing = parts.len > 0;
                    } else {
                        array_push(&parts, el);
                        trailing = false;
                    }
                } else if (parts.len == 0) {
                    if (!abs) {
                        array_push(&parts, el);
                        trailing = false;
                    }
                } else if (!sv_eq_cstr(array_last(&parts), "..")) {
                    parts.len--;
                    trailing = parts.len > 0;
                } else {
                    array_push(&parts, el);
                    trailing = false;
                }
            } else if (el.len == 0 || sv_eq_cstr(el, ".")) {
                if (has_filename) trailing = true;
            } else {
                array_push(&parts, el);
                trailing = false;
            }
        }
        i = k;
    }
    if ((abs ? 1u : 0u) + parts.len + (trailing ? 1u : 0u) >= 2) {
        if (trailing && sv_eq_cstr(array_last(&parts), "..")) trailing = false;
    }
    Str out = STR_INIT;
    if (abs) str_push(&out, '/');
    for (size_t k = 0; k < parts.len; k++) {
        if (k) str_push(&out, '/');
        str_append(&out, parts.items[k]);
    }
    if (trailing) str_push(&out, '/');
    if (out.len == 0) str_push(&out, '.');
    array_free(&parts);
    str_free(path);
    *path = out;
}

// ---- files -----------------------------------------------------------------------------------------------------

static bool file_stamp(const char *path, int64_t *stamp) {
    if (!fs_is_file(path)) return false;
    int64_t t = 0;
    uint64_t size = 0;
    if (!fs_mtime_ns(path, &t) || !fs_file_size(path, &size)) return false;
    *stamp = t ^ (int64_t)(size << 1);
    return true;
}

static bool is_file(const Str *p) { return fs_is_file(str_cstr(p)); }
static bool is_dir(const Str *p) { return fs_is_dir(str_cstr(p)); }

static bool read_json(const Str *p, JsonValue *out) {
    Str text = STR_INIT;
    bool ok = fs_read_file(str_cstr(p), &text) && json_parse(str_view(&text), out) && out->type == JSON_OBJECT;
    str_free(&text);
    return ok;
}

static Str expand_home(StrView p) {
    if (p.len >= 1 && p.ptr[0] == '~' && (p.len == 1 || p.ptr[1] == '/')) {
        const char *home = getenv("HOME");
        if (home) {
            Str s = str_from_cstr(home);
            str_append(&s, sv_tail(p, 1));
            return s;
        }
    }
    return str_from(p);
}

static const JsonValue *json_get(const JsonValue *obj, const char *key) {
    return obj ? json_object_get(obj, sv_from_cstr(key)) : NULL;
}

static bool json_is(const JsonValue *v, JsonType t) { return v && v->type == t; }

// A relative path to a declaration file, as package.json's `types` gives it ("index.d.ts",
// "./dist/index", "lib/main.js").
static Str dts_for_file(StrView base);

// The declarations of a package directory (or any directory imported as one): package.json's
// `types` / `typings` / `exports["."].types`, else index.d.ts.
static Str dts_for_dir(StrView dir) {
    Str dir_s = str_from(dir);
    if (!is_dir(&dir_s)) {
        str_free(&dir_s);
        return (Str)STR_INIT;
    }
    str_free(&dir_s);
    JsonValue pkg;
    json_init(&pkg);
    Str pj = path_div_cstr(dir, "package.json");
    if (read_json(&pj, &pkg)) {
        StrList cands = STRLIST_INIT;
        static const char *const kKeys[] = {"types", "typings"};
        for (size_t k = 0; k < 2; k++) {
            const JsonValue *v = json_get(&pkg, kKeys[k]);
            if (json_is(v, JSON_STRING) && v->string.len) strlist_push(&cands, str_view(&v->string));
        }
        const JsonValue *ex = json_get(&pkg, "exports");
        const JsonValue *dot = json_is(ex, JSON_OBJECT) && json_is(json_get(ex, "."), JSON_OBJECT) ? json_get(ex, ".") : ex;
        if (json_is(dot, JSON_OBJECT)) {
            const JsonValue *t = json_get(dot, "types");
            if (json_is(t, JSON_STRING)) strlist_push(&cands, str_view(&t->string));
            static const char *const kConds[] = {"require", "import", "node", "default"};
            for (size_t k = 0; k < 4; k++) {
                const JsonValue *c = json_get(dot, kConds[k]);
                if (json_is(c, JSON_OBJECT) && json_is(json_get(c, "types"), JSON_STRING))
                    strlist_push(&cands, str_view(&json_get(c, "types")->string));
            }
        }
        for (size_t k = 0; k < cands.len; k++) {
            Str p = path_div(dir, str_view(&cands.items[k]));
            path_normal(&p);
            if (is_file(&p) && ends_with(str_view(&p), ".ts")) {
                strlist_free(&cands);
                json_free(&pkg);
                str_free(&pj);
                return p;
            }
            Str f = dts_for_file(str_view(&p));
            if (f.len) {
                str_free(&p);
                strlist_free(&cands);
                json_free(&pkg);
                str_free(&pj);
                return f;
            }
            str_free(&f);
            Str idx = path_div_cstr(str_view(&p), "index.d.ts");
            str_free(&p);
            if (is_file(&idx)) {
                strlist_free(&cands);
                json_free(&pkg);
                str_free(&pj);
                return idx;
            }
            str_free(&idx);
        }
        strlist_free(&cands);
    }
    json_free(&pkg);
    str_free(&pj);
    Str idx = path_div_cstr(dir, "index.d.ts");
    if (is_file(&idx)) {
        path_normal(&idx);
        return idx;
    }
    str_free(&idx);
    return (Str)STR_INIT;
}

// `x.js` -> `x.d.ts` (`.mjs` -> `.d.mts`, `.cjs` -> `.d.cts`, a native `.node` -> `.d.ts`);
// an extensionless or other `x` -> `x.d.ts`.
static Str dts_for_file(StrView s) {
    static const char *const kExt[][2] = {{".js", ".d.ts"},   {".jsx", ".d.ts"},  {".mjs", ".d.mts"},
                                          {".cjs", ".d.cts"}, {".node", ".d.ts"}, {".ts", ".d.ts"}};
    for (size_t k = 0; k < sizeof kExt / sizeof kExt[0]; k++) {
        if (!ends_with(s, kExt[k][0])) continue;
        const StrView stem = sv_make(s.ptr, s.len - strlen(kExt[k][0]));
        Str whole = str_from(s);
        if (ends_with(stem, ".d")) {  // already a declaration file
            if (is_file(&whole)) return whole;
            str_free(&whole);
            return (Str)STR_INIT;
        }
        str_free(&whole);
        Str cand = str_from(stem);
        str_append_cstr(&cand, kExt[k][1]);
        if (is_file(&cand)) return cand;
        str_free(&cand);
        if (strcmp(kExt[k][1], ".d.ts") != 0) {
            cand = str_from(stem);
            str_append_cstr(&cand, ".d.ts");
            if (is_file(&cand)) return cand;
            str_free(&cand);
        }
        return (Str)STR_INIT;
    }
    static const char *const kDts[] = {".d.ts", ".d.mts", ".d.cts"};
    for (size_t k = 0; k < 3; k++) {
        Str cand = str_from(s);
        str_append_cstr(&cand, kDts[k]);
        if (is_file(&cand)) return cand;
        str_free(&cand);
    }
    return (Str)STR_INIT;
}

static Str dts_for_path(StrView base) {
    Str f = dts_for_file(base);
    if (f.len) return f;
    str_free(&f);
    return dts_for_dir(base);
}

// `@scope/pkg/sub` -> {"@scope/pkg", "sub"}.
static void split_package(StrView spec, StrView *pkg, StrView *sub) {
    size_t slash = sv_find_char(spec, '/', 0);
    if (spec.len && spec.ptr[0] == '@' && slash != SV_NPOS) slash = sv_find_char(spec, '/', slash + 1);
    *pkg = slash == SV_NPOS ? spec : sv_make(spec.ptr, slash);
    *sub = slash == SV_NPOS ? sv_make("", 0) : sv_tail(spec, slash + 1);
}

// A specifier with nothing that could leave the directory it is looked up in.
static bool safe_specifier(StrView spec) {
    if (spec.len == 0 || spec.ptr[0] == '/' || spec.ptr[0] == '.' || sv_find_char(spec, '\\', 0) != SV_NPOS)
        return false;
    size_t i = 0;
    while (i <= spec.len) {
        size_t j = sv_find_char(spec, '/', i);
        if (j == SV_NPOS) j = spec.len;
        const StrView part = sv_make(spec.ptr + i, j - i);
        if (part.len == 0 || sv_eq_cstr(part, ".") || sv_eq_cstr(part, "..")) return false;
        i = j + 1;
    }
    return true;
}

static Str in_package(StrView pkg_dir, StrView sub) {
    if (sub.len == 0) return dts_for_dir(pkg_dir);
    Str p = path_div(pkg_dir, sub);
    Str f = dts_for_path(str_view(&p));
    str_free(&p);
    return f;
}

typedef struct CachedDts {
    int64_t stamp;
    const JsDtsModule *module;  // one reference
} CachedDts;

static Once g_once = ONCE_INIT;
static Mutex g_mutex;
static StrMap g_dts;  // path -> CachedDts

static void cache_init(void) {
    mutex_init(&g_mutex);
    strmap_init(&g_dts, sizeof(CachedDts));
}

// ---- JsDtsScope / JsDtsModule ----------------------------------------------------------------------------------

const JsDtsDecl *js_dts_scope_find(const JsDtsScope *scope, StrView name) {
    for (const JsDtsScope *s = scope; s; s = s->parent) {
        JsDtsDecl *const *d = (JsDtsDecl *const *)strmap_get(&s->decls, name);
        if (d) return *d;
    }
    return NULL;
}

const JsDtsDecl *js_dts_scope_export(const JsDtsScope *s, StrView name) {
    if (!s->explicit_exports) {
        JsDtsDecl *const *d = (JsDtsDecl *const *)strmap_get(&s->decls, name);
        return d ? *d : NULL;
    }
    const Str *local = (const Str *)strmap_get(&s->exports, name);
    return local ? js_dts_scope_find(s, str_view(local)) : NULL;
}

void js_dts_scope_exports(const JsDtsScope *s, JsDtsExportArray *out) {
    if (!s->explicit_exports) {
        size_t *order = strmap_sorted_order(&s->decls);
        for (size_t i = 0; i < strmap_len(&s->decls); i++) {
            JsDtsExport e = {strmap_key_at(&s->decls, order[i]), *(JsDtsDecl **)strmap_value_at(&s->decls, order[i])};
            array_push(out, e);
        }
        free(order);
        return;
    }
    size_t *order = strmap_sorted_order(&s->exports);
    for (size_t i = 0; i < strmap_len(&s->exports); i++) {
        const StrView key = strmap_key_at(&s->exports, order[i]);
        if (sv_eq_cstr(key, "default") || sv_eq_cstr(key, "export=")) continue;
        const JsDtsDecl *d = js_dts_scope_find(s, str_view((const Str *)strmap_value_at(&s->exports, order[i])));
        if (d) {
            JsDtsExport e = {key, d};
            array_push(out, e);
        }
    }
    free(order);
}

const JsDtsDecl *js_dts_scope_export_equals(const JsDtsScope *s) {
    const Str *local = (const Str *)strmap_get(&s->exports, SV_LIT("export="));
    return local ? js_dts_scope_find(s, str_view(local)) : NULL;
}

static const JsDtsDecl *class_of_type_in(const JsDtsScope *in, StrView type, int depth) {
    if (!in || depth > 8) return NULL;
    // The first alternative of a union (or part of an intersection) that is not null-ish.
    NameArray alts = ARRAY_INIT;
    {
        int d = 0;
        size_t cur = 0;
        for (size_t i = 0; i < type.len; i++) {
            const char c = type.ptr[i];
            if (c == '<' || c == '(' || c == '[' || c == '{') d++;
            if (c == '>' || c == ')' || c == ']' || c == '}') d--;
            if (d == 0 && (c == '|' || c == '&')) {
                array_push(&alts, trim_view(sv_make(type.ptr + cur, i - cur)));
                cur = i + 1;
                continue;
            }
        }
        array_push(&alts, trim_view(sv_tail(type, cur)));
    }
    const JsDtsDecl *result = NULL;
    for (size_t k = 0; k < alts.len; k++) {
        StrView a = alts.items[k];
        if (a.len == 0 || sv_eq_cstr(a, "null") || sv_eq_cstr(a, "undefined") || sv_eq_cstr(a, "void")) continue;
        if (sv_starts_with(a, SV_LIT("readonly "))) a = trim_view(sv_tail(a, 9));
        if (ends_with(a, "[]")) break;
        const size_t lt = sv_find_char(a, '<', 0);
        if (lt != SV_NPOS) a = trim_view(sv_make(a.ptr, lt));
        // ns.Name: the first part by scope, the rest through namespaces.
        const JsDtsDecl *d = NULL;
        size_t i = 0;
        bool bad = false;
        while (i <= a.len) {
            size_t dot = sv_find_char(a, '.', i);
            if (dot == SV_NPOS) dot = a.len;
            const StrView part = sv_make(a.ptr + i, dot - i);
            for (size_t j = 0; j < part.len; j++) {
                const unsigned char c = (unsigned char)part.ptr[j];
                if (!(isalnum(c) || c == '_' || c == '$' || c >= 0x80)) {
                    bad = true;
                    break;
                }
            }
            if (bad || part.len == 0) {
                bad = true;
                break;
            }
            if (!d) {
                d = js_dts_scope_find(in, part);
            } else {
                d = d->ns ? js_dts_scope_export(d->ns, part) : NULL;
            }
            if (!d) break;
            i = dot + 1;
        }
        if (bad || !d) break;
        if (d->kind == JS_DTS_CLASS || d->kind == JS_DTS_INTERFACE) result = d;
        else if (d->kind == JS_DTS_TYPE_ALIAS) result = class_of_type_in(d->scope, str_view(&d->type), depth + 1);
        break;
    }
    array_free(&alts);
    return result;
}

const JsDtsDecl *js_dts_class_of_type(const JsDtsModule *m, const JsDtsScope *in, StrView type) {
    return class_of_type_in(in ? in : &m->root, type, 0);
}

typedef ARRAY(const JsDtsDecl *) DeclPtrArray;

static bool seen_insert(DeclPtrArray *seen, const JsDtsDecl *d) {
    for (size_t i = 0; i < seen->len; i++) {
        if (seen->items[i] == d) return false;
    }
    array_push(seen, d);
    return true;
}

void js_dts_members(const JsDtsModule *m, const JsDtsDecl *cls, bool statics, JsDtsOwnedMemberArray *out) {
    StrMap names;
    strmap_init(&names, 1);
    DeclPtrArray seen = ARRAY_INIT;
    DeclPtrArray queue = ARRAY_INIT;
    array_push(&queue, cls);
    for (size_t q = 0; q < queue.len && q < 64; q++) {
        const JsDtsDecl *c = queue.items[q];
        if (!c || !seen_insert(&seen, c)) continue;
        for (size_t i = 0; i < c->members.len; i++) {
            const JsDtsMember *mem = &c->members.items[i];
            if (mem->kind == JS_DTS_ENUM_MEMBER || mem->is_static != statics || sv_eq_cstr(str_view(&mem->access), "private"))
                continue;
            bool added = false;
            strmap_put(&names, str_view(&mem->name), &added);
            if (added) {
                JsDtsOwnedMember om = {c, mem};
                array_push(out, om);
            }
        }
        for (size_t i = 0; i < c->bases.len; i++) {
            const JsDtsDecl *b = js_dts_class_of_type(m, c->scope, str_view(&c->bases.items[i]));
            array_push(&queue, b);
        }
    }
    array_free(&queue);
    array_free(&seen);
    strmap_free(&names);
}

const JsDtsMember *js_dts_member(const JsDtsModule *m, const JsDtsDecl *cls, StrView name, bool statics,
                                 const JsDtsDecl **owner) {
    DeclPtrArray seen = ARRAY_INIT;
    DeclPtrArray queue = ARRAY_INIT;
    array_push(&queue, cls);
    const JsDtsMember *found = NULL;
    for (size_t q = 0; q < queue.len && q < 64 && !found; q++) {
        const JsDtsDecl *c = queue.items[q];
        if (!c || !seen_insert(&seen, c)) continue;
        for (size_t i = 0; i < c->members.len; i++) {
            const JsDtsMember *mem = &c->members.items[i];
            if (mem->kind == JS_DTS_ENUM_MEMBER || mem->is_static != statics || !sv_eq(str_view(&mem->name), name))
                continue;
            if (owner) *owner = c;
            found = mem;
            break;
        }
        if (found) break;
        for (size_t i = 0; i < c->bases.len; i++) {
            const JsDtsDecl *b = js_dts_class_of_type(m, c->scope, str_view(&c->bases.items[i]));
            array_push(&queue, b);
        }
    }
    array_free(&queue);
    array_free(&seen);
    return found;
}

JsDtsModule *js_dts_parse(StrView text, StrView path) {
    JsDtsModule *m = (JsDtsModule *)xcalloc(1, sizeof *m);
    m->path = str_from(path);
    scope_init(&m->root, NULL);
    strmap_init(&m->ambient, sizeof(JsDtsScope *));
    atomic_int_store(&m->refs, 1);
    JsParseOptions o;
    js_parse_options_init(&o);
    o.typescript = true;
    o.dts = true;
    o.source_type = JS_SOURCE_MODULE;
    JsParseResult parse;
    js_parse(&parse, text, &o);
    if (parse.program) {
        Reader r = {m, text, &parse, 0, 0};
        statements(&r, &jn_body_list(parse.program), &m->root);
    }
    js_parse_result_free(&parse);
    return m;
}

void js_dts_module_retain(const JsDtsModule *m) {
    if (m) atomic_int_add(&((JsDtsModule *)m)->refs, 1);
}

void js_dts_module_release(const JsDtsModule *cm) {
    if (!cm) return;
    JsDtsModule *m = (JsDtsModule *)cm;
    if (atomic_int_add(&m->refs, -1) != 1) return;
    str_free(&m->path);
    scope_free(&m->root);
    for (size_t i = 0; i < strmap_len(&m->ambient); i++) {
        JsDtsScope *s = *(JsDtsScope **)strmap_value_at(&m->ambient, i);
        scope_free(s);
        free(s);
    }
    strmap_free(&m->ambient);
    free(m);
}

void js_dts_type_dirs(StrList *out) {
    const char *env = getenv("MEP_JS_TYPES");
    if (!env) return;
#if defined(_WIN32)
    const char sep = ';';
#else
    const char sep = ':';
#endif
    const char *start = env;
    for (const char *p = env;; p++) {
        if (*p == sep || *p == 0) {
            if (p > start) {
                Str h = expand_home(sv_make(start, (size_t)(p - start)));
                strlist_push(out, str_view(&h));
                str_free(&h);
            }
            start = p + 1;
            if (*p == 0) break;
        }
    }
}

static void resolve(Str *out, StrView doc_path, StrView spec) {
    if (spec.len == 0) return;
    if (sv_starts_with(spec, SV_LIT("node:"))) return;  // node's own modules: not ours to document
    const bool relative = sv_eq_cstr(spec, ".") || sv_eq_cstr(spec, "..") || sv_starts_with(spec, SV_LIT("./")) ||
                          sv_starts_with(spec, SV_LIT("../"));
    const bool absolute = path_absolute(spec);
    // $MEP_JS_TYPES first, for bare specifiers.
    if (!relative && !absolute && safe_specifier(spec)) {
        StrList dirs = STRLIST_INIT;
        js_dts_type_dirs(&dirs);
        for (size_t i = 0; i < dirs.len; i++) {
            Str base = path_div(str_view(&dirs.items[i]), spec);
            Str f = str_from(str_view(&base));
            str_append_cstr(&f, ".d.ts");
            if (is_file(&f)) {
                *out = f;
                str_free(&base);
                strlist_free(&dirs);
                return;
            }
            str_free(&f);
            Str idx = path_div_cstr(str_view(&base), "index.d.ts");
            str_free(&base);
            if (is_file(&idx)) {
                *out = idx;
                strlist_free(&dirs);
                return;
            }
            str_free(&idx);
        }
        strlist_free(&dirs);
    }
    if (absolute) {
        Str p = str_from(spec);
        path_normal(&p);
        *out = dts_for_path(str_view(&p));
        str_free(&p);
        return;
    }
    if (doc_path.len == 0) return;
    const StrView dir = path_parent(doc_path);
    if (relative) {
        Str p = path_div(dir, spec);
        path_normal(&p);
        *out = dts_for_path(str_view(&p));
        str_free(&p);
        return;
    }
    if (!safe_specifier(spec)) return;
    StrView pkg, sub;
    split_package(spec, &pkg, &sub);
    // A package importing itself by name: the nearest package.json's `name`.
    for (StrView d = dir; d.len;) {
        JsonValue pj;
        json_init(&pj);
        Str pjp = path_div_cstr(d, "package.json");
        const bool ok = read_json(&pjp, &pj);
        str_free(&pjp);
        if (ok) {
            const JsonValue *name = json_get(&pj, "name");
            if (json_is(name, JSON_STRING) && sv_eq(str_view(&name->string), pkg)) {
                Str f = in_package(d, sub);
                if (f.len) {
                    json_free(&pj);
                    *out = f;
                    return;
                }
                str_free(&f);
            }
            json_free(&pj);
            break;
        }
        json_free(&pj);
        const StrView up = path_parent(d);
        if (sv_eq(up, d)) break;
        d = up;
    }
    // node_modules, then @types, in each directory up.
    Str types_name = str_from(pkg);
    if (types_name.len && types_name.ptr[0] == '@') {
        str_erase(&types_name, 0, 1);
        const size_t slash = sv_find_char(str_view(&types_name), '/', 0);
        if (slash != SV_NPOS) {
            str_erase(&types_name, slash, 1);
            str_insert(&types_name, slash, SV_LIT("__"));
        }
    }
    for (StrView d = dir; d.len;) {
        Str nm = path_div_cstr(d, "node_modules");
        if (is_dir(&nm)) {
            Str pdir = path_div(str_view(&nm), pkg);
            Str f = in_package(str_view(&pdir), sub);
            str_free(&pdir);
            if (f.len == 0) {
                str_free(&f);
                Str at = path_div_cstr(str_view(&nm), "@types");
                Str tdir = path_div(str_view(&at), str_view(&types_name));
                f = in_package(str_view(&tdir), sub);
                str_free(&at);
                str_free(&tdir);
            }
            if (f.len) {
                str_free(&nm);
                str_free(&types_name);
                *out = f;
                return;
            }
            str_free(&f);
        }
        str_free(&nm);
        const StrView up = path_parent(d);
        if (sv_eq(up, d)) break;
        d = up;
    }
    str_free(&types_name);
}

void js_dts_resolve(Str *out, StrView doc_path, StrView specifier) {
    Str r = STR_INIT;
    resolve(&r, doc_path, specifier);
    str_set(out, str_view(&r));
    str_free(&r);
}

const JsDtsModule *js_dts_load(StrView path) {
    int64_t stamp = 0;
    Str p = str_from(path);
    if (path.len == 0 || !file_stamp(str_cstr(&p), &stamp)) {
        str_free(&p);
        return NULL;
    }
    once_run(&g_once, cache_init);
    mutex_lock(&g_mutex);
    CachedDts *c = (CachedDts *)strmap_get(&g_dts, path);
    if (c && c->stamp == stamp) {
        const JsDtsModule *m = c->module;
        js_dts_module_retain(m);
        mutex_unlock(&g_mutex);
        str_free(&p);
        return m;
    }
    mutex_unlock(&g_mutex);
    Str text = STR_INIT;
    if (!fs_read_file(str_cstr(&p), &text)) {
        str_free(&p);
        str_free(&text);
        return NULL;
    }
    str_free(&p);
    JsDtsModule *mod = js_dts_parse(str_view(&text), path);
    str_free(&text);
    js_dts_module_retain(mod);  // the cache's reference
    mutex_lock(&g_mutex);
    c = (CachedDts *)strmap_put(&g_dts, path, NULL);
    const JsDtsModule *old = c->module;
    c->stamp = stamp;
    c->module = mod;
    mutex_unlock(&g_mutex);
    js_dts_module_release(old);
    return mod;
}

// ---- rendering -------------------------------------------------------------------------------------------------

void js_dts_signature_label(Str *out, const JsDtsSignature *s, StrView name) {
    str_append(out, name);
    str_append(out, str_view(&s->type_params));
    str_append(out, str_view(&s->params));
    if (s->ret.len) {
        str_append_cstr(out, ": ");
        str_append(out, str_view(&s->ret));
    }
}

static void footer(Str *out, const JsDtsModule *m) {
    const StrView p = str_view(&m->path);
    const StrView dir = path_filename(path_parent(p));
    str_append_cstr(out, "\n\n*declared in `");
    if (dir.len) {
        str_append(out, dir);
        str_push(out, '/');
    }
    str_append(out, path_filename(p));
    str_append_cstr(out, "`*");
}

// The distinct JSDoc of a run of overloads, in order.
static Str sig_docs(const JsDtsSignatureArray *sigs) {
    Str out = STR_INIT;
    for (size_t i = 0; i < sigs->len; i++) {
        const StrView d = str_view(&sigs->items[i].doc);
        if (d.len == 0) continue;
        bool dup = false;
        for (size_t j = 0; j < i && !dup; j++) dup = sv_eq(str_view(&sigs->items[j].doc), d);
        if (dup) continue;
        if (out.len) str_append_cstr(&out, "\n\n");
        str_append(&out, d);
    }
    return out;
}

typedef struct MemberListCtx {
    const JsDtsDecl *d;
    int n;
} MemberListCtx;

static void member_list_add(MemberListCtx *cx, Str *dst, StrView name, const JsDtsDecl *owner) {
    if (++cx->n > 60) return;
    if (dst->len) str_append_cstr(dst, ", ");
    str_push(dst, '`');
    str_append(dst, name);
    str_push(dst, '`');
    if (owner != cx->d) {
        str_append_cstr(dst, " *(");
        str_append(dst, str_view(&owner->name));
        str_append_cstr(dst, ")*");
    }
}

static void member_list(Str *out, const JsDtsModule *m, const JsDtsDecl *d) {
    Str methods = STR_INIT, props = STR_INIT, statics = STR_INIT;
    MemberListCtx cx = {d, 0};
    JsDtsOwnedMemberArray ms = ARRAY_INIT;
    js_dts_members(m, d, false, &ms);
    for (size_t i = 0; i < ms.len; i++)
        member_list_add(&cx, ms.items[i].member->kind == JS_DTS_METHOD ? &methods : &props,
                        str_view(&ms.items[i].member->name), ms.items[i].owner);
    if (d->kind == JS_DTS_CLASS) {
        ms.len = 0;
        js_dts_members(m, d, true, &ms);
        for (size_t i = 0; i < ms.len; i++)
            member_list_add(&cx, &statics, str_view(&ms.items[i].member->name), ms.items[i].owner);
    }
    array_free(&ms);
    if (methods.len) {
        str_append_cstr(out, "\n\n**Methods:** ");
        str_append(out, str_view(&methods));
    }
    if (props.len) {
        str_append_cstr(out, "\n\n**Properties:** ");
        str_append(out, str_view(&props));
    }
    if (statics.len) {
        str_append_cstr(out, "\n\n**Static:** ");
        str_append(out, str_view(&statics));
    }
    str_free(&methods);
    str_free(&props);
    str_free(&statics);
}

void js_dts_decl_hover(Str *out, const JsDtsModule *m, const JsDtsDecl *d) {
    str_append_cstr(out, "```ts\n");
    Str docs = str_from(str_view(&d->doc));
    switch (d->kind) {
        case JS_DTS_FUNCTION:
            for (size_t i = 0; i < d->sigs.len; i++) {
                str_append_cstr(out, "function ");
                js_dts_signature_label(out, &d->sigs.items[i], str_view(&d->name));
                str_push(out, '\n');
            }
            str_free(&docs);
            docs = sig_docs(&d->sigs);
            break;
        case JS_DTS_CLASS: {
            str_append_cstr(out, d->abstract_ ? "abstract class " : "class ");
            str_append(out, str_view(&d->name));
            str_append(out, str_view(&d->type_params));
            if (d->bases.len) {
                str_append_cstr(out, " extends ");
                str_append(out, str_view(&d->bases.items[0]));
            }
            str_push(out, '\n');
            if (!d->abstract_) {
                for (size_t i = 0; i < d->sigs.len; i++) {
                    str_append_cstr(out, "new ");
                    js_dts_signature_label(out, &d->sigs.items[i], str_view(&d->name));
                    str_push(out, '\n');
                }
            }
            Str ctor_docs = sig_docs(&d->sigs);
            if (ctor_docs.len) {
                if (docs.len) str_append_cstr(&docs, "\n\n");
                str_append(&docs, str_view(&ctor_docs));
            }
            str_free(&ctor_docs);
            break;
        }
        case JS_DTS_INTERFACE:
            str_append_cstr(out, "interface ");
            str_append(out, str_view(&d->name));
            str_append(out, str_view(&d->type_params));
            for (size_t i = 0; i < d->bases.len; i++) {
                str_append_cstr(out, i ? ", " : " extends ");
                str_append(out, str_view(&d->bases.items[i]));
            }
            str_push(out, '\n');
            break;
        case JS_DTS_ENUM:
            str_append_cstr(out, d->const_enum ? "const enum " : "enum ");
            str_append(out, str_view(&d->name));
            str_append_cstr(out, " {\n");
            for (size_t i = 0; i < d->members.len; i++) {
                const JsDtsMember *mm = &d->members.items[i];
                str_append_cstr(out, "    ");
                str_append(out, str_view(&mm->name));
                if (mm->type.len) {
                    str_append_cstr(out, " = ");
                    str_append(out, str_view(&mm->type));
                }
                str_append_cstr(out, ",\n");
            }
            str_append_cstr(out, "}\n");
            break;
        case JS_DTS_VARIABLE:
            if (d->var_kind.len) str_append(out, str_view(&d->var_kind));
            else str_append_cstr(out, "var");
            str_push(out, ' ');
            str_append(out, str_view(&d->name));
            if (d->type.len) {
                str_append_cstr(out, ": ");
                str_append(out, str_view(&d->type));
            }
            str_push(out, '\n');
            break;
        case JS_DTS_NAMESPACE:
            str_append_cstr(out, "namespace ");
            str_append(out, str_view(&d->name));
            str_push(out, '\n');
            break;
        case JS_DTS_TYPE_ALIAS:
            str_append_cstr(out, "type ");
            str_append(out, str_view(&d->name));
            str_append(out, str_view(&d->type_params));
            str_append_cstr(out, " = ");
            str_append(out, str_view(&d->type));
            str_push(out, '\n');
            break;
        default:
            break;
    }
    str_append_cstr(out, "```");
    if (docs.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, str_view(&docs));
    }
    str_free(&docs);
    if (d->kind == JS_DTS_CLASS || d->kind == JS_DTS_INTERFACE) member_list(out, m, d);
    if (d->ns) {
        Str names = STR_INIT;
        int n = 0;
        JsDtsExportArray ex = ARRAY_INIT;
        js_dts_scope_exports(d->ns, &ex);
        for (size_t i = 0; i < ex.len; i++) {
            if (++n > 40) break;
            if (names.len) str_append_cstr(&names, ", ");
            str_push(&names, '`');
            str_append(&names, ex.items[i].name);
            str_push(&names, '`');
        }
        array_free(&ex);
        if (names.len) {
            str_append_cstr(out, "\n\n**Namespace:** ");
            str_append(out, str_view(&names));
        }
        str_free(&names);
    }
    footer(out, m);
}

void js_dts_member_hover(Str *out, const JsDtsModule *m, const JsDtsDecl *owner, const JsDtsMember *mem) {
    str_append_cstr(out, "```ts\n");
    Str docs = str_from(str_view(&mem->doc));
    Str mods = STR_INIT;
    if (mem->access.len) {
        str_append(&mods, str_view(&mem->access));
        str_push(&mods, ' ');
    }
    if (mem->is_static) str_append_cstr(&mods, "static ");
    switch (mem->kind) {
        case JS_DTS_METHOD: {
            Str full = str_from(str_view(&owner->name));
            str_push(&full, '.');
            str_append(&full, str_view(&mem->name));
            for (size_t i = 0; i < mem->sigs.len; i++) {
                str_append_cstr(out, "(method) ");
                str_append(out, str_view(&mods));
                js_dts_signature_label(out, &mem->sigs.items[i], str_view(&full));
                str_push(out, '\n');
            }
            str_free(&full);
            str_free(&docs);
            docs = sig_docs(&mem->sigs);
            break;
        }
        case JS_DTS_PROPERTY:
            str_append_cstr(out, "(property) ");
            str_append(out, str_view(&mods));
            if (mem->readonly) str_append_cstr(out, "readonly ");
            str_append(out, str_view(&owner->name));
            str_push(out, '.');
            str_append(out, str_view(&mem->name));
            if (mem->optional) str_push(out, '?');
            if (mem->type.len) {
                str_append_cstr(out, ": ");
                str_append(out, str_view(&mem->type));
            }
            str_push(out, '\n');
            break;
        case JS_DTS_ENUM_MEMBER:
            str_append_cstr(out, "(enum member) ");
            str_append(out, str_view(&owner->name));
            str_push(out, '.');
            str_append(out, str_view(&mem->name));
            if (mem->type.len) {
                str_append_cstr(out, " = ");
                str_append(out, str_view(&mem->type));
            }
            str_push(out, '\n');
            if (docs.len == 0) str_set(&docs, str_view(&owner->doc));
            break;
        default:
            break;
    }
    str_free(&mods);
    str_append_cstr(out, "```");
    if (docs.len) {
        str_append_cstr(out, "\n\n");
        str_append(out, str_view(&docs));
    }
    str_free(&docs);
    footer(out, m);
}

void js_dts_module_note(Str *out, const JsDtsModule *m, const JsDtsScope *scope) {
    Str names = STR_INIT;
    int n = 0;
    JsDtsExportArray ex = ARRAY_INIT;
    js_dts_scope_exports(scope, &ex);
    for (size_t i = 0; i < ex.len; i++) {
        if (ex.items[i].decl->kind == JS_DTS_INTERFACE || ex.items[i].decl->kind == JS_DTS_TYPE_ALIAS) continue;
        if (++n > 24) {
            str_append_cstr(&names, ", ...");
            break;
        }
        if (names.len) str_append_cstr(&names, ", ");
        str_push(&names, '`');
        str_append(&names, ex.items[i].name);
        str_push(&names, '`');
    }
    array_free(&ex);
    str_append_cstr(out, "**Exports:** ");
    if (names.len) str_append(out, str_view(&names));
    else str_append_cstr(out, "*none*");
    str_free(&names);
    footer(out, m);
}
