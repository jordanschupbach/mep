// mep-js-lsp's scope analysis: see js_lsp_internal.h for the model. Also
// the document's position helpers, the eslint comment directives, and the
// vocabulary lookups (with the little type inference hover and completion
// use for `obj.` members).
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/sort.h"
#include "js_lsp_internal.h"

static uint64_t pk(const void *p) { return (uint64_t)(uintptr_t)p; }
static bool sveq(StrView a, const char *b) { return sv_eq_cstr(a, b); }
static Str str_empty(void) {
    Str s = STR_INIT;
    return s;
}

// ---- positions ----------------------------------------------------------------------------------------------

void jslsp_pos(const JsLspDoc *doc, uint32_t off, int *line, int *col) {
    const int o = (int)(off < doc->text.len ? off : doc->text.len);
    // std::upper_bound over line_starts.
    size_t first = 0, len = doc->line_starts.len;
    while (len > 0) {
        const size_t half = len >> 1;
        const size_t middle = first + half;
        if (o < doc->line_starts.items[middle]) {
            len = half;
        } else {
            first = middle + 1;
            len = len - half - 1;
        }
    }
    const int l = (int)first - 1;
    *line = l;
    *col = o - doc->line_starts.items[(size_t)l];
}

uint32_t jslsp_off(const JsLspDoc *doc, int line, int col) {
    if (line < 0) return 0;
    if ((size_t)line >= doc->line_starts.len) return (uint32_t)doc->text.len;
    const int ls = doc->line_starts.items[(size_t)line];
    const int len = (int)doc->lines.items[(size_t)line].len;
    int c = col < len ? col : len;
    if (c < 0) c = 0;
    return (uint32_t)(ls + c);
}

JsLspRange jslsp_range(const JsLspDoc *doc, uint32_t a, uint32_t b) {
    JsLspRange r;
    jslsp_pos(doc, a, &r.line, &r.col);
    jslsp_pos(doc, a > b ? a : b, &r.end_line, &r.end_col);
    return r;
}

int jslsp_line_of(const JsLspDoc *doc, uint32_t off) {
    int l = 0, c = 0;
    jslsp_pos(doc, off, &l, &c);
    return l;
}

StrView jslsp_slice(const JsLspDoc *doc, uint32_t a, uint32_t b) {
    if (b > (uint32_t)doc->text.len) b = (uint32_t)doc->text.len;
    return b > a ? sv_make(doc->text.ptr + a, b - a) : sv_make("", 0);
}

const JsNode *jslsp_parent(const JsLspDoc *doc, const JsNode *n) {
    const JsNode *const *p = (const JsNode *const *)intmap_get(&doc->parent, pk(n));
    return p ? *p : NULL;
}

JsScope *jslsp_global(const JsLspDoc *doc) { return doc->scopes.len ? doc->scopes.items[0] : NULL; }

JsVar *jslsp_decl_var(const JsLspDoc *doc, const JsNode *id) {
    JsVar **v = (JsVar **)intmap_get(&doc->decl_var, pk(id));
    return v ? *v : NULL;
}

JsRef *jslsp_id_ref(const JsLspDoc *doc, const JsNode *id) {
    JsRef **r = (JsRef **)intmap_get(&doc->id_ref, pk(id));
    return r ? *r : NULL;
}

bool jslsp_scope_function_like(const JsScope *s) {
    return s->kind == JSS_FUNCTION || s->kind == JSS_GLOBAL || s->kind == JSS_MODULE || s->kind == JSS_TS_MODULE;
}

JsVar *jslsp_scope_find(const JsScope *s, StrView n) {
    JsVar **v = (JsVar **)strmap_get(&s->names, n);
    return v ? *v : NULL;
}

JsScope *jslsp_scope_at(const JsLspDoc *doc, uint32_t off) {
    JsScope *s = jslsp_global(doc);
    if (!s) return NULL;
    for (;;) {
        JsScope *next = NULL;
        for (size_t i = 0; i < s->kids.len; i++) {
            JsScope *k = s->kids.items[i];
            // A scope that ends in `}` does not contain the position just after it.
            const bool brace = k->end > 0 && k->end <= doc->text.len && doc->text.ptr[k->end - 1] == '}';
            if (k->start <= off && (brace ? off < k->end : off <= k->end)) next = k;
        }
        if (!next) return s;
        s = next;
    }
}

const JsHit *jslsp_hit_at(const JsLspDoc *doc, uint32_t off) {
    const JsHit *best = NULL;
    // std::upper_bound by start.
    size_t first = 0, len = doc->hits.len;
    while (len > 0) {
        const size_t half = len >> 1;
        const size_t middle = first + half;
        if (off < doc->hits.items[middle].start) {
            len = half;
        } else {
            first = middle + 1;
            len = len - half - 1;
        }
    }
    size_t it = first;
    while (it > 0) {
        --it;
        const JsHit *h = &doc->hits.items[it];
        if (h->start + 400 < off) break;
        if (off <= h->end && (!best || h->start > best->start)) best = h;
    }
    return best;
}

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static StrView trim(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && is_space(s.ptr[a])) a++;
    while (b > a && is_space(s.ptr[b - 1])) b--;
    return sv_make(s.ptr + a, b - a);
}

// A JSDoc block's text (between `/**` and `*/`) as markdown.
Str jslsp_jsdoc_markdown(StrView body) {
    StrList lines = STRLIST_INIT;
    size_t i = 0;
    while (i <= body.len) {
        size_t nl = sv_find_char(body, '\n', i);
        if (nl == SV_NPOS) nl = body.len;
        StrView l = sv_sub(body, i, nl - i);
        if (l.len && l.ptr[l.len - 1] == '\r') l.len--;
        size_t k = 0;
        while (k < l.len && (l.ptr[k] == ' ' || l.ptr[k] == '\t')) k++;
        if (k < l.len && l.ptr[k] == '*') {
            k++;
            if (k < l.len && l.ptr[k] == ' ') k++;
        }
        strlist_push(&lines, sv_tail(l, k));
        i = nl + 1;
    }
    size_t a = 0, b = lines.len;
    while (a < b && trim(str_view(&lines.items[a])).len == 0) a++;
    while (b > a && trim(str_view(&lines.items[b - 1])).len == 0) b--;
    Str out = STR_INIT;
    bool in_tags = false;
    for (size_t j = a; j < b; j++) {
        const StrView l = str_view(&lines.items[j]);
        const StrView t = trim(l);
        if (t.len && t.ptr[0] == '@') {
            // @tag {Type} name rest
            size_t p = 1;
            while (p < t.len && !is_space(t.ptr[p])) p++;
            const StrView tag = sv_sub(t, 1, p - 1);
            StrView rest = trim(sv_tail(t, p));
            StrView type = sv_make("", 0);
            if (rest.len && rest.ptr[0] == '{') {
                int depth = 0;
                size_t q = 0;
                for (; q < rest.len; q++) {
                    if (rest.ptr[q] == '{') depth++;
                    if (rest.ptr[q] == '}' && --depth == 0) break;
                }
                type = sv_sub(rest, 1, q > 0 ? q - 1 : 0);
                rest = q < rest.len ? trim(sv_tail(rest, q + 1)) : sv_make("", 0);
            }
            Str line = STR_INIT;
            str_append_cstr(&line, "*@");
            str_append(&line, tag);
            str_push(&line, '*');
            if (sveq(tag, "param") || sveq(tag, "arg") || sveq(tag, "argument") || sveq(tag, "property") ||
                sveq(tag, "prop")) {
                size_t q = 0;
                while (q < rest.len && !is_space(rest.ptr[q])) q++;
                const StrView name = sv_sub(rest, 0, q);
                StrView desc = trim(sv_tail(rest, q));
                if (desc.len > 1 && desc.ptr[0] == '-' && desc.ptr[1] == ' ') desc = sv_tail(desc, 2);
                if (name.len) {
                    str_append_cstr(&line, " `");
                    str_append(&line, name);
                    str_push(&line, '`');
                }
                if (type.len) {
                    str_append_cstr(&line, " `");
                    str_append(&line, type);
                    str_push(&line, '`');
                }
                if (desc.len) {
                    str_append_cstr(&line, " — ");
                    str_append(&line, desc);
                }
            } else {
                if (type.len) {
                    str_append_cstr(&line, " `");
                    str_append(&line, type);
                    str_push(&line, '`');
                }
                if (rest.len) {
                    str_push(&line, ' ');
                    str_append(&line, rest);
                }
            }
            if (out.len) str_append_cstr(&out, "\n\n");
            str_append(&out, str_view(&line));
            str_free(&line);
            in_tags = true;
            continue;
        }
        if (in_tags && t.len) {
            str_push(&out, ' ');
            str_append(&out, t);
            continue;
        }
        if (out.len) str_push(&out, '\n');
        str_append(&out, l);
    }
    strlist_free(&lines);
    return out;
}

static bool is_directive_comment(StrView v) {
    size_t i = 0;
    while (i < v.len && (is_space(v.ptr[i]) || v.ptr[i] == '*')) i++;
    v = sv_tail(v, i);
    static const char *const kPrefixes[] = {"eslint",          "global ",  "globals ", "exported ",
                                            "jshint",          "istanbul", "@ts-",     "prettier-ignore",
                                            "c8 ",             "jscs:",    "webpackChunkName", "#__PURE__",
                                            "@__PURE__"};
    for (size_t k = 0; k < sizeof kPrefixes / sizeof kPrefixes[0]; k++) {
        if (sv_starts_with(v, sv_from_cstr(kPrefixes[k]))) return true;
    }
    return false;
}

// libstdc++'s std::lower_bound over the comments, by `c.end <= off`.
static size_t comments_lower_bound(const JsCommentArray *cs, uint32_t off) {
    size_t first = 0, len = cs->len;
    while (len > 0) {
        const size_t half = len >> 1;
        const size_t middle = first + half;
        if (cs->items[middle].end <= off) {
            first = middle + 1;
            len = len - half - 1;
        } else {
            len = half;
        }
    }
    return first;
}

static bool gap_ok(const JsLspDoc *doc, uint32_t from, uint32_t to) {
    int newlines = 0;
    for (uint32_t i = from; i < to && i < doc->text.len; i++) {
        if (doc->text.ptr[i] == '\n') newlines++;
        if (!is_space(doc->text.ptr[i])) return false;
    }
    return newlines <= 1;
}

Str jslsp_doc_comment_for(const JsLspDoc *doc, const JsNode *n) {
    // Climb to the statement (or member) the documentation is written above.
    const JsNode *a = n;
    for (;;) {
        const JsNode *p = jslsp_parent(doc, a);
        if (!p) break;
        if (p->type == JSN_VariableDeclarator || p->type == JSN_ExportNamedDeclaration ||
            p->type == JSN_ExportDefaultDeclaration) {
            a = p;
            continue;
        }
        if (p->type == JSN_VariableDeclaration) {
            if (jn_declarations(p).count == 1 || jn_declarations(p).items[0] == a) {
                a = p;
                continue;
            }
            // A later declarator of several: its own statement is not the anchor. (The C++
            // `continue`d here with `a` unchanged, which never ended.)
            break;
        }
        if ((p->type == JSN_Property || p->type == JSN_MethodDefinition || p->type == JSN_PropertyDefinition) &&
            (jn_value(p) == a || jn_key(p) == a)) {
            a = p;
            break;
        }
        if (p->type == JSN_AssignmentExpression && jn_right(p) == a) {
            a = p;
            continue;
        }
        if (p->type == JSN_ExpressionStatement) {
            a = p;
            break;
        }
        break;
    }
    const JsCommentArray *cs = &doc->parse.comments;
    const size_t it = comments_lower_bound(cs, a->start);
    if (it == 0) return str_empty();
    const size_t k = it - 1;
    const JsComment *c = &cs->items[k];
    if (!gap_ok(doc, c->end, a->start)) return str_empty();
    if (is_directive_comment(c->value)) return str_empty();
    if (c->block) {
        if (c->value.len == 0 || c->value.ptr[0] != '*') return str_empty();
        return jslsp_jsdoc_markdown(sv_tail(c->value, 1));
    }
    // A run of // comments, each alone on its line.
    StrList got = STRLIST_INIT;
    uint32_t next_start = a->start;
    for (size_t j = k + 1; j-- > 0;) {
        const JsComment *cj = &cs->items[j];
        if (cj->block || !gap_ok(doc, cj->end, next_start)) break;
        const int l = jslsp_line_of(doc, cj->start);
        const StrView line = str_view(&doc->lines.items[(size_t)l]);
        size_t first = 0;
        while (first < line.len && (line.ptr[first] == ' ' || line.ptr[first] == '\t')) first++;
        if (first == line.len || (uint32_t)doc->line_starts.items[(size_t)l] + first != cj->start) break;
        if (is_directive_comment(cj->value)) break;
        StrView v = cj->value;
        if (v.len && v.ptr[0] == ' ') v = sv_tail(v, 1);
        strlist_push(&got, v);
        next_start = cj->start;
    }
    Str out = STR_INIT;
    for (size_t j = got.len; j-- > 0;) {
        if (out.len) str_push(&out, '\n');
        str_append(&out, str_view(&got.items[j]));
    }
    strlist_free(&got);
    return out;
}

// ---- names ----------------------------------------------------------------------------------------------------

bool jslsp_is_reserved_word(StrView s) {
    static const char *const kWords[] = {
        "break",  "case",    "catch",     "class",     "const",     "continue", "debugger", "default", "delete",
        "do",     "else",    "enum",      "export",    "extends",   "false",    "finally",  "for",     "function",
        "if",     "import",  "in",        "instanceof", "new",      "null",     "return",   "super",   "switch",
        "this",   "throw",   "true",      "try",       "typeof",    "var",      "void",     "while",   "with",
        "yield",  "let",     "static",    "implements", "interface", "package", "private",  "protected", "public",
        "await",  "arguments", "eval"};
    for (size_t i = 0; i < sizeof kWords / sizeof kWords[0]; i++) {
        if (sveq(s, kWords[i])) return true;
    }
    return false;
}

static bool ident_start(unsigned char c) { return isalpha(c) || c == '_' || c == '$' || c >= 0x80; }

bool jslsp_is_identifier_name(StrView s) {
    if (s.len == 0) return false;
    if (!ident_start((unsigned char)s.ptr[0])) return false;
    for (size_t i = 0; i < s.len; i++) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (!ident_start(c) && !isdigit(c)) return false;
    }
    return true;
}

StrView jslsp_name_of(const JsNode *id) { return id ? id->str : sv_make("", 0); }

static int min_int(int a, int b) { return a < b ? a : b; }

int jslsp_edit_distance(StrView a, StrView b, int cap) {
    const size_t n = a.len, m = b.len;
    if ((n > m ? n - m : m - n) > (size_t)cap) return cap + 1;
    const size_t w = m + 1;
    int *d = (int *)xcalloc((n + 1) * w, sizeof(int));
#define D(i, j) d[(i) * w + (j)]
    for (size_t i = 0; i <= n; i++) D(i, 0) = (int)i;
    for (size_t j = 0; j <= m; j++) D(0, j) = (int)j;
    for (size_t i = 1; i <= n; i++) {
        int row_min = cap + 1;
        for (size_t j = 1; j <= m; j++) {
            const int cost = a.ptr[i - 1] == b.ptr[j - 1] ? 0 : 1;
            D(i, j) = min_int(min_int(D(i - 1, j) + 1, D(i, j - 1) + 1), D(i - 1, j - 1) + cost);
            if (i > 1 && j > 1 && a.ptr[i - 1] == b.ptr[j - 2] && a.ptr[i - 2] == b.ptr[j - 1])
                D(i, j) = min_int(D(i, j), D(i - 2, j - 2) + 1);
            row_min = min_int(row_min, D(i, j));
        }
        if (row_min > cap) {
            free(d);
            return cap + 1;
        }
    }
    const int r = D(n, m);
#undef D
    free(d);
    return r;
}

bool jslsp_same_node(const JsNode *a, const JsNode *b, bool tokens) {
    if (!a || !b) return a == b;
    if (a->type != b->type) return false;
    if (a->type == JSN_Literal) {
        if (a->lit != b->lit) return false;
        if (a->lit == JS_LIT_NUMBER) return a->num == b->num || (a->num != a->num && b->num != b->num);
        if (a->lit == JS_LIT_STRING || a->lit == JS_LIT_BIGINT) return sv_eq(a->str2, b->str2);
        if (a->lit == JS_LIT_REGEXP) return tokens && sv_eq(a->str, b->str);  // two literals, two objects
        return sv_eq(a->str, b->str);
    }
    const uint32_t mask = JS_FLAG_COMPUTED | JS_FLAG_OPTIONAL | JS_FLAG_PREFIX | JS_FLAG_STATIC | JS_FLAG_ASYNC |
                          JS_FLAG_GENERATOR;
    if ((a->flags & mask) != (b->flags & mask) || !sv_eq(a->op, b->op) || !sv_eq(a->kind, b->kind)) return false;
    if (a->type == JSN_Identifier || a->type == JSN_PrivateIdentifier || a->type == JSN_JSXIdentifier ||
        a->type == JSN_TemplateElement) {
        if (!sv_eq(a->str, b->str)) return false;
    }
    // Calls, `new`, functions and classes make a new value each time they run.
    if (!tokens && (a->type == JSN_CallExpression || a->type == JSN_NewExpression ||
                    a->type == JSN_FunctionExpression || a->type == JSN_ArrowFunctionExpression ||
                    a->type == JSN_ClassExpression || a->type == JSN_ObjectExpression ||
                    a->type == JSN_ArrayExpression || a->type == JSN_UpdateExpression ||
                    a->type == JSN_AssignmentExpression || a->type == JSN_AwaitExpression ||
                    a->type == JSN_YieldExpression || a->type == JSN_TaggedTemplateExpression ||
                    a->type == JSN_ImportExpression))
        return false;
    for (int i = 0; i < 4; i++) {
        if (!jslsp_same_node(a->kid[i], b->kid[i], tokens)) return false;
    }
    for (int i = 0; i < 2; i++) {
        if (a->list[i].count != b->list[i].count) return false;
        for (uint32_t j = 0; j < a->list[i].count; j++) {
            if (!jslsp_same_node(a->list[i].items[j], b->list[i].items[j], tokens)) return false;
        }
    }
    return true;
}

// ---- the scope walk --------------------------------------------------------------------------------------------

static bool has_use_strict(const JsNode *body_owner) {
    // Program or a function's BlockStatement body: the directive prologue.
    const JsNodeList l = jn_body_list(body_owner);
    for (uint32_t i = 0; i < l.count; i++) {
        const JsNode *s = l.items[i];
        if (!s || s->type != JSN_ExpressionStatement || !jn_has(s, JS_FLAG_HAS_DIRECTIVE)) break;
        if (sveq(s->str, "use strict")) return true;
    }
    return false;
}

// Whether the value of expression `e` is thrown away: it is a statement, a
// for-update, or a sequence item that is.
static bool result_unused(const JsLspDoc *doc, const JsNode *e) {
    for (;;) {
        const JsNode *p = jslsp_parent(doc, e);
        if (!p) return false;
        if (p->type == JSN_ExpressionStatement) return true;
        if (p->type == JSN_ForStatement) return jn_update(p) == e || jn_init(p) == e;
        if (p->type == JSN_SequenceExpression) {
            if (jn_expressions(p).count > 0 && jn_expressions(p).items[jn_expressions(p).count - 1] != e) return true;
            e = p;
            continue;
        }
        if (p->type == JSN_ChainExpression || p->type == JSN_ParenthesizedExpression) {
            e = p;
            continue;
        }
        return false;
    }
}

typedef struct Builder {
    JsLspDoc *doc;
    JsScope *cur;
    int ambient;                  // inside `declare ...` / a .d.ts: nothing here is reported unused
    JsScopePtrArray infer_scope;  // where a conditional type's `infer X` declares X
} Builder;

typedef struct PatternInfo {
    JsVarKind kind;
    JsScope *target;
    const JsNode *decl;
    int param_index;
} PatternInfo;

static void visit(Builder *b, const JsNode *n);
static void visit_type(Builder *b, const JsNode *n);

static uint8_t ns_of(JsVarKind k) {
    switch (k) {
        case JSV_CLASS:
        case JSV_CLASS_NAME:
        case JSV_IMPORT:
        case JSV_ENUM:
        case JSV_NAMESPACE:
            return JS_NS_ANY;
        case JSV_INTERFACE:
        case JSV_TYPE_ALIAS:
        case JSV_TYPE_PARAM:
            return JS_NS_TYPE;
        default:
            return JS_NS_VALUE;
    }
}

static bool js_decl_kind(JsVarKind k) { return k == JSV_VAR || k == JSV_FUNCTION || k == JSV_PARAM; }

static JsScope *new_scope(Builder *b, JsScopeKind kind, const JsNode *node) {
    JsScope *s = (JsScope *)xcalloc(1, sizeof *s);
    strmap_init(&s->names, sizeof(JsVar *));
    array_push(&b->doc->scopes, s);
    s->kind = kind;
    s->node = node;
    s->parent = b->cur;
    if (node) {
        s->start = node->start;
        s->end = node->end;
    }
    if (b->cur) {
        s->strict = b->cur->strict;
        array_push(&b->cur->kids, s);
    }
    b->cur = s;
    return s;
}

static void pop_scope(Builder *b) { b->cur = b->cur->parent; }

static JsScope *function_scope(JsScope *s) {
    while (s && !jslsp_scope_function_like(s)) s = s->parent;
    return s;
}

static void set_decl_var(JsLspDoc *doc, const JsNode *id, JsVar *v) {
    *(JsVar **)intmap_put(&doc->decl_var, pk(id), NULL) = v;
}

// `signature`: a function overload signature (TSDeclareFunction), which the implementation
// (or another signature) merges with instead of redeclaring.
static JsVar *declare(Builder *b, JsScope *s, const JsNode *id, JsVarKind kind, const JsNode *decl,
                      const JsNode *init, bool signature) {
    JsLspDoc *doc = b->doc;
    const StrView name = jslsp_name_of(id);
    const uint8_t ns = ns_of(kind);
    JsVar *v = jslsp_scope_find(s, name);
    if (v) {
        if (id) {
            array_push(&v->ids, id);
            set_decl_var(doc, id, v);
            if (!doc->typescript) {
                if (js_decl_kind(kind)) v->redeclared = true;
            } else if (signature) {
                v->overloaded = true;
            } else if (kind == JSV_FUNCTION && v->signature_only) {
                v->signature_only = false;  // the implementation after its overloads
            } else if (js_decl_kind(kind) && js_decl_kind(v->kind) && !v->signature_only) {
                v->redeclared = true;
            }
            // Declaration merging: a type-only name that gains a value takes the value's kind
            // (and so does an import a local value merges with: it can only have been a type).
            if (((v->ns & JS_NS_VALUE) == 0 && (ns & JS_NS_VALUE) != 0) ||
                (doc->typescript && v->kind == JSV_IMPORT && kind != JSV_IMPORT && (ns & JS_NS_VALUE) != 0)) {
                v->kind = kind;
                v->decl = decl;
                v->init = init;
                v->has_value = v->has_value || init != NULL;
            }
            v->ns = (uint8_t)(v->ns | ns);
            v->ambient = v->ambient && b->ambient > 0;
        }
        return v;
    }
    v = (JsVar *)xcalloc(1, sizeof *v);
    v->param_index = -1;
    array_push(&doc->vars, v);
    v->name = name;
    v->kind = kind;
    v->scope = s;
    v->decl = decl;
    v->init = init;
    v->has_value = init != NULL;
    v->ns = ns;
    v->ambient = b->ambient > 0;
    v->signature_only = signature;
    v->overloaded = signature;
    if (id) {
        array_push(&v->ids, id);
        set_decl_var(doc, id, v);
    }
    array_push(&s->vars, v);
    *(JsVar **)strmap_put(&s->names, name, NULL) = v;
    return v;
}

static JsRef *add_ref(Builder *b, const JsNode *id, bool read, bool write, uint8_t ns) {
    JsRef *r = (JsRef *)xcalloc(1, sizeof *r);
    array_push(&b->doc->refs, r);
    r->id = id;
    r->from = b->cur;
    r->read = read;
    r->write = write;
    r->ns = ns;
    *(JsRef **)intmap_put(&b->doc->id_ref, pk(id), NULL) = r;
    return r;
}

static void member(Builder *b, const JsNode *key) {
    if (key && (key->type == JSN_Identifier || key->type == JSN_PrivateIdentifier)) {
        JsHit h;
        memset(&h, 0, sizeof h);
        h.start = key->start;
        h.end = key->end;
        h.node = key;
        h.member = true;
        array_push(&b->doc->hits, h);
    }
}

static void visit_list(Builder *b, JsNodeList l) {
    for (uint32_t i = 0; i < l.count; i++) visit(b, l.items[i]);
}

static void declare_pattern(Builder *b, const JsNode *p, const PatternInfo *info, bool in_pattern, bool rest_sibling,
                            bool shorthand, const JsNode *init) {
    if (!p) return;
    // TypeScript: `x: T`, `{a}: T`, `...rest: T[]`, and a parameter's decorators.
    visit_list(b, jn_decorators(p));
    if (jn_typeAnnotation(p) && p->type != JSN_AssignmentPattern) visit_type(b, jn_typeAnnotation(p));
    switch (p->type) {
        case JSN_Identifier: {
            JsVar *v = declare(b, info->target, p, info->kind, info->decl, init, false);
            if (v->ids.len == 1) {
                v->param_index = info->param_index;
                v->in_pattern = in_pattern;
                v->rest_sibling = rest_sibling;
            }
            if (shorthand) v->shorthand_pattern = true;
            break;
        }
        case JSN_ObjectPattern: {
            const JsNodeList props = jn_properties(p);
            const bool has_rest = props.count > 0 && props.items[props.count - 1] &&
                                  props.items[props.count - 1]->type == JSN_RestElement;
            for (uint32_t i = 0; i < props.count; i++) {
                const JsNode *prop = props.items[i];
                if (!prop) continue;
                if (prop->type == JSN_RestElement) {
                    declare_pattern(b, jn_argument(prop), info, true, false, false, NULL);
                    continue;
                }
                if (jn_has(prop, JS_FLAG_COMPUTED)) {
                    visit(b, jn_key(prop));
                } else if (!jn_has(prop, JS_FLAG_SHORTHAND)) {
                    member(b, jn_key(prop));
                }
                declare_pattern(b, jn_value(prop), info, true, has_rest, jn_has(prop, JS_FLAG_SHORTHAND), NULL);
            }
            break;
        }
        case JSN_ArrayPattern: {
            const JsNodeList els = jn_elements(p);
            for (uint32_t i = 0; i < els.count; i++) declare_pattern(b, els.items[i], info, true, false, false, NULL);
            break;
        }
        case JSN_AssignmentPattern:
            declare_pattern(b, jn_left(p), info, in_pattern, rest_sibling, shorthand, init);
            visit(b, jn_right(p));
            break;
        case JSN_RestElement:
            declare_pattern(b, jn_argument(p), info, in_pattern, false, false, NULL);
            break;
        default:
            visit(b, p);
            break;
    }
}

static void assign_target(Builder *b, const JsNode *p, bool read_too, bool shorthand) {
    if (!p) return;
    switch (p->type) {
        case JSN_Identifier: {
            JsRef *r = add_ref(b, p, read_too, true, JS_NS_VALUE);
            r->shorthand = shorthand;
            break;
        }
        case JSN_ObjectPattern: {
            const JsNodeList props = jn_properties(p);
            for (uint32_t i = 0; i < props.count; i++) {
                const JsNode *prop = props.items[i];
                if (!prop) continue;
                if (prop->type == JSN_RestElement) {
                    assign_target(b, jn_argument(prop), false, false);
                    continue;
                }
                if (jn_has(prop, JS_FLAG_COMPUTED)) {
                    visit(b, jn_key(prop));
                } else if (!jn_has(prop, JS_FLAG_SHORTHAND)) {
                    member(b, jn_key(prop));
                }
                assign_target(b, jn_value(prop), false, jn_has(prop, JS_FLAG_SHORTHAND));
            }
            break;
        }
        case JSN_ArrayPattern: {
            const JsNodeList els = jn_elements(p);
            for (uint32_t i = 0; i < els.count; i++) assign_target(b, els.items[i], false, false);
            break;
        }
        case JSN_AssignmentPattern:
            assign_target(b, jn_left(p), false, shorthand);
            visit(b, jn_right(p));
            break;
        case JSN_RestElement:
            assign_target(b, jn_argument(p), false, false);
            break;
        case JSN_ParenthesizedExpression:
        case JSN_TSNonNullExpression:
            assign_target(b, jn_expression(p), read_too, false);
            break;
        case JSN_TSAsExpression:
        case JSN_TSSatisfiesExpression:
        case JSN_TSTypeAssertion:
            assign_target(b, jn_expression(p), read_too, false);
            visit_type(b, jn_typeAnnotation(p));
            break;
        default:
            visit(b, p);
            break;
    }
}

static bool is_signature(const JsNode *fn) {
    return fn->type == JSN_TSDeclareFunction || fn->type == JSN_TSEmptyBodyFunctionExpression;
}

// `<T extends C = D, U>`: the names go into the current scope, then their constraints and
// defaults are visited (they may name each other).
static void declare_type_params(Builder *b, const JsNode *decl) {
    if (!decl) return;
    const JsNodeList ps = jn_params(decl);
    for (uint32_t i = 0; i < ps.count; i++) {
        const JsNode *tp = ps.items[i];
        if (tp && jn_name(tp) && jn_name(tp)->type == JSN_Identifier)
            declare(b, b->cur, jn_name(tp), JSV_TYPE_PARAM, tp, NULL, false);
    }
    for (uint32_t i = 0; i < ps.count; i++) {
        const JsNode *tp = ps.items[i];
        if (!tp) continue;
        visit_type(b, jn_constraint(tp));
        visit_type(b, jn_defaultType(tp));
    }
}

// A parameter of a signature (a function type, an overload, an interface method): no
// variable, only its types.
static void param_types_only(Builder *b, const JsNode *p) {
    if (!p) return;
    visit_list(b, jn_decorators(p));
    switch (p->type) {
        case JSN_TSParameterProperty:
            param_types_only(b, jn_parameter(p));
            return;
        case JSN_AssignmentPattern:
            param_types_only(b, jn_left(p));
            visit(b, jn_right(p));
            return;
        case JSN_RestElement:
            visit_type(b, jn_typeAnnotation(p));
            param_types_only(b, jn_argument(p));
            return;
        case JSN_ObjectPattern: {
            visit_type(b, jn_typeAnnotation(p));
            const JsNodeList props = jn_properties(p);
            for (uint32_t i = 0; i < props.count; i++) {
                const JsNode *prop = props.items[i];
                if (!prop) continue;
                if (prop->type == JSN_RestElement) {
                    param_types_only(b, jn_argument(prop));
                } else {
                    if (jn_has(prop, JS_FLAG_COMPUTED)) visit(b, jn_key(prop));
                    param_types_only(b, jn_value(prop));
                }
            }
            return;
        }
        case JSN_ArrayPattern: {
            visit_type(b, jn_typeAnnotation(p));
            const JsNodeList els = jn_elements(p);
            for (uint32_t i = 0; i < els.count; i++) param_types_only(b, els.items[i]);
            return;
        }
        default:
            visit_type(b, jn_typeAnnotation(p));
            return;
    }
}

static void visit_function(Builder *b, const JsNode *fn) {
    const bool arrow = fn->type == JSN_ArrowFunctionExpression;
    const bool signature = is_signature(fn);
    const bool amb = jn_has_ts(fn, JS_TS_DECLARE);
    if (amb) b->ambient++;
    bool name_scope = false;
    if (fn->type == JSN_FunctionExpression && jn_id(fn)) {
        new_scope(b, JSS_FUNCTION_NAME, fn);
        declare(b, b->cur, jn_id(fn), JSV_FUNCTION_NAME, fn, fn, false);
        name_scope = true;
    }
    JsScope *s = new_scope(b, JSS_FUNCTION, fn);
    declare_type_params(b, jn_typeParameters(fn));
    if (signature) {
        const JsNodeList ps = jn_params(fn);
        for (uint32_t i = 0; i < ps.count; i++) param_types_only(b, ps.items[i]);
        visit_type(b, jn_returnType(fn));
        pop_scope(b);
        if (amb) b->ambient--;
        return;
    }
    const JsNode *body = jn_body(fn);
    if (body && body->type == JSN_BlockStatement && has_use_strict(body)) s->strict = true;
    if (!arrow) {
        JsVar *a = (JsVar *)xcalloc(1, sizeof *a);
        a->param_index = -1;
        a->ns = JS_NS_VALUE;
        array_push(&b->doc->vars, a);
        a->name = SV_LIT("arguments");
        a->kind = JSV_ARGUMENTS;
        a->scope = s;
        a->decl = fn;
        array_push(&s->vars, a);
        *(JsVar **)strmap_put(&s->names, SV_LIT("arguments"), NULL) = a;
    }
    const JsNodeList params = jn_params(fn);
    for (uint32_t i = 0; i < params.count; i++) {
        const JsNode *p = params.items[i];
        if (!p) continue;
        // `function f(this: Window)`: a type for `this`, not a parameter.
        if (p->type == JSN_Identifier && sveq(p->str, "this")) {
            visit_type(b, jn_typeAnnotation(p));
            continue;
        }
        const PatternInfo info = {JSV_PARAM, s, fn, (int)i};
        if (p->type == JSN_TSParameterProperty) {
            // `constructor(private x)`: a parameter that is also a member.
            visit_list(b, jn_decorators(p));
            const JsNode *inner = jn_parameter(p);
            const JsNode *id = inner && inner->type == JSN_AssignmentPattern ? jn_left(inner) : inner;
            declare_pattern(b, inner, &info, false, false, false, NULL);
            if (id && id->type == JSN_Identifier) {
                JsVar *v = jslsp_decl_var(b->doc, id);
                if (v) v->param_property = true;
            }
            continue;
        }
        declare_pattern(b, p, &info, p->type != JSN_Identifier, false, false, NULL);
    }
    visit_type(b, jn_returnType(fn));
    if (body && body->type == JSN_BlockStatement) {
        visit_list(b, jn_body_list(body));
    } else {
        visit(b, body);
    }
    pop_scope(b);
    if (name_scope) pop_scope(b);
    if (amb) b->ambient--;
}

static bool is_class_member(const JsNode *m) {
    switch (m->type) {
        case JSN_MethodDefinition:
        case JSN_PropertyDefinition:
        case JSN_TSAbstractMethodDefinition:
        case JSN_TSAbstractPropertyDefinition:
        case JSN_AccessorProperty:
        case JSN_TSAbstractAccessorProperty:
            return true;
        default:
            return false;
    }
}

static void visit_class(Builder *b, const JsNode *cls) {
    const bool amb = jn_has_ts(cls, JS_TS_DECLARE);
    if (amb) b->ambient++;
    visit_list(b, jn_decorators(cls));
    visit(b, jn_superClass(cls));
    JsScope *s = new_scope(b, JSS_CLASS, cls);
    s->strict = true;
    if (cls->type == JSN_ClassExpression && jn_id(cls)) declare(b, s, jn_id(cls), JSV_CLASS_NAME, cls, cls, false);
    declare_type_params(b, jn_typeParameters(cls));
    visit_type(b, jn_typeArguments(cls));  // `extends Base<T>`
    const JsNodeList impls = jn_implements(cls);
    for (uint32_t i = 0; i < impls.count; i++) visit_type(b, impls.items[i]);
    const JsNode *body = jn_body(cls);
    if (body) {
        const JsNodeList ms = jn_body_list(body);
        for (uint32_t i = 0; i < ms.count; i++) {
            const JsNode *m = ms.items[i];
            if (!m) continue;
            if (is_class_member(m)) {
                visit_list(b, jn_decorators(m));
                if (jn_has(m, JS_FLAG_COMPUTED))
                    visit(b, jn_key(m));
                else
                    member(b, jn_key(m));
                visit_type(b, jn_typeAnnotation(m));
                const bool decl = jn_has_ts(m, JS_TS_DECLARE);
                if (decl) b->ambient++;
                visit(b, jn_value(m));
                if (decl) b->ambient--;
            } else {
                visit(b, m);
            }
        }
    }
    pop_scope(b);
    if (amb) b->ambient--;
}

// ---- TypeScript types ----

// The leftmost name of `A`, `A.B.C` (TSQualifiedName) or `a.b` (a heritage expression): a
// reference; the rest are member names.
static void entity_ref(Builder *b, const JsNode *n, uint8_t ns, bool in_type) {
    while (n && (n->type == JSN_TSQualifiedName || n->type == JSN_MemberExpression)) {
        if (n->type == JSN_MemberExpression && jn_has(n, JS_FLAG_COMPUTED)) {
            visit(b, jn_property(n));
        } else {
            member(b, jn_right(n));
        }
        n = jn_left(n);
    }
    if (n && n->type == JSN_Identifier && !sveq(n->str, "this")) {
        JsRef *r = add_ref(b, n, true, false, ns);
        r->in_type = in_type;
    } else if (n && n->type != JSN_Identifier) {
        visit(b, n);
    }
}

static void type_member_key(Builder *b, const JsNode *m) {
    if (!jn_key(m)) return;
    if (jn_has(m, JS_FLAG_COMPUTED))
        visit(b, jn_key(m));
    else
        member(b, jn_key(m));
}

static bool is_type_node(int t) {
    switch (t) {
        case JSN_TSTypeAnnotation:
        case JSN_TSTypeParameterDeclaration:
        case JSN_TSTypeParameter:
        case JSN_TSTypeParameterInstantiation:
        case JSN_TSAnyKeyword:
        case JSN_TSUnknownKeyword:
        case JSN_TSNumberKeyword:
        case JSN_TSObjectKeyword:
        case JSN_TSBooleanKeyword:
        case JSN_TSBigIntKeyword:
        case JSN_TSStringKeyword:
        case JSN_TSSymbolKeyword:
        case JSN_TSVoidKeyword:
        case JSN_TSUndefinedKeyword:
        case JSN_TSNullKeyword:
        case JSN_TSNeverKeyword:
        case JSN_TSIntrinsicKeyword:
        case JSN_TSThisType:
        case JSN_TSTypeReference:
        case JSN_TSQualifiedName:
        case JSN_TSArrayType:
        case JSN_TSTupleType:
        case JSN_TSNamedTupleMember:
        case JSN_TSOptionalType:
        case JSN_TSRestType:
        case JSN_TSUnionType:
        case JSN_TSIntersectionType:
        case JSN_TSFunctionType:
        case JSN_TSConstructorType:
        case JSN_TSTypeLiteral:
        case JSN_TSPropertySignature:
        case JSN_TSMethodSignature:
        case JSN_TSIndexSignature:
        case JSN_TSCallSignatureDeclaration:
        case JSN_TSConstructSignatureDeclaration:
        case JSN_TSTypeOperator:
        case JSN_TSIndexedAccessType:
        case JSN_TSConditionalType:
        case JSN_TSInferType:
        case JSN_TSMappedType:
        case JSN_TSLiteralType:
        case JSN_TSTemplateLiteralType:
        case JSN_TSTypeQuery:
        case JSN_TSImportType:
        case JSN_TSTypePredicate:
        case JSN_TSInterfaceBody:
        case JSN_TSInterfaceHeritage:
        case JSN_TSClassImplements:
            return true;
        default:
            return false;
    }
}

static void visit_type(Builder *b, const JsNode *n) {
    if (!n) return;
    switch (n->type) {
        case JSN_Identifier:
        case JSN_TSThisType:
        case JSN_TSLiteralType:
            break;
        case JSN_TSTypeReference:
            entity_ref(b, jn_typeName(n), JS_NS_TYPE, true);
            visit_type(b, jn_typeArguments(n));
            break;
        case JSN_TSQualifiedName:
            entity_ref(b, n, JS_NS_TYPE, true);
            break;
        case JSN_TSInterfaceHeritage:
        case JSN_TSClassImplements:
            entity_ref(b, jn_expression(n), JS_NS_TYPE, true);
            visit_type(b, jn_typeArguments(n));
            break;
        case JSN_TSTypeQuery: {
            // `typeof x` in a type: the value x.
            const JsNode *e = jn_exprName(n);
            if (e && e->type == JSN_TSImportType)
                visit_type(b, e);
            else
                entity_ref(b, e, JS_NS_VALUE, true);
            visit_type(b, jn_typeArguments(n));
            break;
        }
        case JSN_TSImportType:
            visit_type(b, jn_typeArguments(n));
            break;
        case JSN_TSPropertySignature:
            type_member_key(b, n);
            visit_type(b, jn_typeAnnotation(n));
            break;
        case JSN_TSMethodSignature:
        case JSN_TSCallSignatureDeclaration:
        case JSN_TSConstructSignatureDeclaration:
        case JSN_TSFunctionType:
        case JSN_TSConstructorType: {
            if (n->type == JSN_TSMethodSignature) type_member_key(b, n);
            new_scope(b, JSS_TYPE, n);
            declare_type_params(b, jn_typeParameters(n));
            const JsNodeList ps = jn_params(n);
            for (uint32_t i = 0; i < ps.count; i++) param_types_only(b, ps.items[i]);
            visit_type(b, jn_returnType(n));
            pop_scope(b);
            break;
        }
        case JSN_TSIndexSignature: {
            const JsNodeList ps = jn_parameters(n);
            for (uint32_t i = 0; i < ps.count; i++) param_types_only(b, ps.items[i]);
            visit_type(b, jn_typeAnnotation(n));
            break;
        }
        case JSN_TSMappedType: {
            new_scope(b, JSS_TYPE, n);
            if (jn_key(n) && jn_key(n)->type == JSN_Identifier) {
                JsVar *v = declare(b, b->cur, jn_key(n), JSV_TYPE_PARAM, n, NULL, false);
                v->no_unused = true;
            }
            visit_type(b, jn_constraint(n));
            visit_type(b, jn_nameType(n));
            visit_type(b, jn_typeAnnotation(n));
            pop_scope(b);
            break;
        }
        case JSN_TSConditionalType: {
            visit_type(b, jn_checkType(n));
            JsScope *s = new_scope(b, JSS_TYPE, n);
            array_push(&b->infer_scope, s);
            visit_type(b, jn_extendsType(n));
            b->infer_scope.len--;
            visit_type(b, jn_trueType(n));
            pop_scope(b);
            visit_type(b, jn_falseType(n));
            break;
        }
        case JSN_TSInferType: {
            const JsNode *tp = jn_typeParameter(n);
            if (tp) {
                if (jn_name(tp) && jn_name(tp)->type == JSN_Identifier)
                    declare(b, b->infer_scope.len == 0 ? b->cur : array_last(&b->infer_scope), jn_name(tp),
                            JSV_TYPE_PARAM, tp, NULL, false);
                visit_type(b, jn_constraint(tp));
            }
            break;
        }
        case JSN_TSTypePredicate:
            visit_type(b, jn_typeAnnotation(n));
            break;
        case JSN_TSNamedTupleMember:
            visit_type(b, jn_elementType(n));
            break;
        case JSN_TSTypeParameterDeclaration:
            declare_type_params(b, n);
            break;
        default: {
            if (!is_type_node(n->type)) {
                visit(b, n);
                break;
            }
            // A conditional type nested in another's `extends` has its own infer scope; any
            // other type node passes the current one through.
            JsNodePtrArray kids = ARRAY_INIT;
            js_collect_children(n, &kids);
            for (size_t i = 0; i < kids.len; i++) visit_type(b, kids.items[i]);
            array_free(&kids);
            break;
        }
    }
}

// `declare` on a statement (or the declaration an export wraps).
static bool declared(const JsNode *n) { return n && jn_has_ts(n, JS_TS_DECLARE); }

static void visit_module_decl(Builder *b, const JsNode *n) {
    const JsNode *id = jn_id(n);
    // `declare module "x" {}` and `declare global {}` augment someone else's names: ambient.
    const bool external = !id || id->type == JSN_Literal || jn_has_ts(n, JS_TS_GLOBAL) || sveq(n->kind, "global");
    const bool amb = declared(n) || external;
    if (amb) b->ambient++;
    if (external) {
        // nothing to declare
    } else if (id && id->type == JSN_Identifier) {
        declare(b, b->cur, id, JSV_NAMESPACE, n, NULL, false);
    } else if (id && id->type == JSN_TSQualifiedName) {
        // `namespace A.B.C {}`: A is the variable, B and C its members.
        const JsNode *q = id;
        while (q && q->type == JSN_TSQualifiedName) {
            member(b, jn_right(q));
            q = jn_left(q);
        }
        if (q && q->type == JSN_Identifier) declare(b, b->cur, q, JSV_NAMESPACE, n, NULL, false);
    }
    const JsNode *body = jn_body(n);
    if (body) {
        new_scope(b, JSS_TS_MODULE, n);
        b->cur->strict = true;
        if (body->type == JSN_TSModuleBlock) {
            visit_list(b, jn_body_list(body));
        } else {
            visit(b, body);
        }
        pop_scope(b);
    }
    if (amb) b->ambient--;
}

static void mark_exported(Builder *b, const JsNode *p) {
    if (!p) return;
    switch (p->type) {
        case JSN_Identifier: {
            JsVar *v = jslsp_decl_var(b->doc, p);
            if (v) v->exported = true;
            break;
        }
        case JSN_VariableDeclaration: {
            const JsNodeList ds = jn_declarations(p);
            for (uint32_t i = 0; i < ds.count; i++) {
                if (ds.items[i]) mark_exported(b, jn_id(ds.items[i]));
            }
            break;
        }
        case JSN_VariableDeclarator:
            mark_exported(b, jn_id(p));
            break;
        case JSN_ObjectPattern: {
            const JsNodeList props = jn_properties(p);
            for (uint32_t i = 0; i < props.count; i++) {
                const JsNode *prop = props.items[i];
                if (prop) mark_exported(b, prop->type == JSN_RestElement ? jn_argument(prop) : jn_value(prop));
            }
            break;
        }
        case JSN_ArrayPattern: {
            const JsNodeList els = jn_elements(p);
            for (uint32_t i = 0; i < els.count; i++) mark_exported(b, els.items[i]);
            break;
        }
        case JSN_AssignmentPattern:
            mark_exported(b, jn_left(p));
            break;
        case JSN_RestElement:
            mark_exported(b, jn_argument(p));
            break;
        case JSN_FunctionDeclaration:
        case JSN_ClassDeclaration:
        case JSN_TSDeclareFunction:
        case JSN_TSInterfaceDeclaration:
        case JSN_TSTypeAliasDeclaration:
        case JSN_TSEnumDeclaration:
        case JSN_TSImportEqualsDeclaration:
            mark_exported(b, jn_id(p));
            break;
        case JSN_TSModuleDeclaration: {
            const JsNode *id = jn_id(p);
            while (id && id->type == JSN_TSQualifiedName) id = jn_left(id);
            mark_exported(b, id);
            break;
        }
        default:
            break;
    }
}

static void jsx_name(Builder *b, const JsNode *n) {
    if (!n) return;
    if (n->type == JSN_JSXIdentifier) {
        const StrView name = n->str;
        if (name.len == 0 || sveq(name, "this")) return;
        const unsigned char c0 = (unsigned char)name.ptr[0];
        if (islower(c0) || sv_find_char(name, '-', 0) != SV_NPOS) return;  // an intrinsic: <div>
        JsRef *r = add_ref(b, n, true, false, JS_NS_VALUE);
        r->jsx = true;
    } else if (n->type == JSN_JSXMemberExpression) {
        const JsNode *root = n;
        while (root && root->type == JSN_JSXMemberExpression) {
            member(b, jn_property(root));
            root = jn_object(root);
        }
        if (root && root->type == JSN_JSXIdentifier && !sveq(root->str, "this")) {
            JsRef *r = add_ref(b, root, true, false, JS_NS_VALUE);
            r->jsx = true;
        }
    }
}

static void generic(Builder *b, const JsNode *n) {
    JsNodePtrArray kids = ARRAY_INIT;
    js_collect_children(n, &kids);
    for (size_t i = 0; i < kids.len; i++) visit(b, kids.items[i]);
    array_free(&kids);
}

static void label_hit(Builder *b, const JsNode *label) {
    if (!label) return;
    JsHit h;
    memset(&h, 0, sizeof h);
    h.start = label->start;
    h.end = label->end;
    h.node = label;
    h.label = true;
    array_push(&b->doc->hits, h);
}

// A destructuring declaration with an initializer: every name in it is written.
static void mark_pattern_init(Builder *b, const JsNode *p) {
    if (!p) return;
    if (p->type == JSN_Identifier) {
        JsVar *v = jslsp_decl_var(b->doc, p);
        if (v) v->has_value = true;
        return;
    }
    JsNodePtrArray kids = ARRAY_INIT;
    js_collect_children(p, &kids);
    for (size_t i = 0; i < kids.len; i++) {
        const JsNode *k = kids.items[i];
        const JsNode *pp = jslsp_parent(b->doc, k);
        // Skip the keys of `{key: value}` and default values.
        if (pp && pp->type == JSN_Property && jn_key(pp) == k && !jn_has(pp, JS_FLAG_SHORTHAND)) continue;
        if (pp && pp->type == JSN_AssignmentPattern && jn_right(pp) == k) continue;
        mark_pattern_init(b, k);
    }
    array_free(&kids);
}

static JsVarKind kind_of(StrView k) {
    if (sveq(k, "var")) return JSV_VAR;
    if (sveq(k, "let")) return JSV_LET;
    if (sveq(k, "const")) return JSV_CONST;
    return JSV_USING;
}

static void visit(Builder *b, const JsNode *n) {
    if (!n) return;
    JsLspDoc *doc = b->doc;
    if (is_type_node(n->type)) {
        visit_type(b, n);
        return;
    }
    switch (n->type) {
        case JSN_Identifier:
            add_ref(b, n, true, false, JS_NS_VALUE);
            break;
        // ---- TypeScript declarations ----
        case JSN_TSInterfaceDeclaration: {
            const bool amb = declared(n);
            if (amb) b->ambient++;
            if (jn_id(n)) declare(b, b->cur, jn_id(n), JSV_INTERFACE, n, NULL, false);
            new_scope(b, JSS_TYPE, n);
            declare_type_params(b, jn_typeParameters(n));
            const JsNodeList ex = jn_extends_list(n);
            for (uint32_t i = 0; i < ex.count; i++) visit_type(b, ex.items[i]);
            visit_type(b, jn_body(n));
            pop_scope(b);
            if (amb) b->ambient--;
            break;
        }
        case JSN_TSTypeAliasDeclaration: {
            const bool amb = declared(n);
            if (amb) b->ambient++;
            if (jn_id(n)) declare(b, b->cur, jn_id(n), JSV_TYPE_ALIAS, n, NULL, false);
            new_scope(b, JSS_TYPE, n);
            declare_type_params(b, jn_typeParameters(n));
            visit_type(b, jn_typeAnnotation(n));
            pop_scope(b);
            if (amb) b->ambient--;
            break;
        }
        case JSN_TSEnumDeclaration: {
            const bool amb = declared(n);
            if (amb) b->ambient++;
            if (jn_id(n)) declare(b, b->cur, jn_id(n), JSV_ENUM, n, n, false);
            // The members are in scope in each other's initializers: `B = A << 1`.
            new_scope(b, JSS_BLOCK, n);
            const JsNode *body = jn_body(n);
            const JsNodeList members = body ? jn_members(body) : jn_members(n);
            for (uint32_t i = 0; i < members.count; i++) {
                const JsNode *m = members.items[i];
                if (m && jn_id(m) && jn_id(m)->type == JSN_Identifier) {
                    JsVar *v = declare(b, b->cur, jn_id(m), JSV_ENUM_MEMBER, m, jn_initializer(m), false);
                    v->no_unused = true;
                }
            }
            for (uint32_t i = 0; i < members.count; i++) {
                const JsNode *m = members.items[i];
                if (m) visit(b, jn_initializer(m));
            }
            pop_scope(b);
            if (amb) b->ambient--;
            break;
        }
        case JSN_TSModuleDeclaration:
            visit_module_decl(b, n);
            break;
        case JSN_TSDeclareFunction: {
            const bool amb = declared(n);
            if (amb) b->ambient++;
            if (jn_id(n)) declare(b, b->cur, jn_id(n), JSV_FUNCTION, n, n, true);
            visit_function(b, n);
            if (amb) b->ambient--;
            break;
        }
        case JSN_TSEmptyBodyFunctionExpression:
            visit_function(b, n);
            break;
        case JSN_TSImportEqualsDeclaration: {
            // `import x = require("m")` / `import x = A.B`.
            if (jn_id(n)) {
                JsVar *v = declare(b, b->cur, jn_id(n), JSV_IMPORT, n, NULL, false);
                if (jn_has_ts(n, JS_TS_TYPE_ONLY)) v->type_only_import = true;
            }
            const JsNode *ref = jn_moduleReference(n);
            if (ref && ref->type != JSN_TSExternalModuleReference) entity_ref(b, ref, JS_NS_ANY, false);
            break;
        }
        case JSN_TSExportAssignment: {
            // `export = x`
            const JsNode *e = jn_expression(n);
            if (e && e->type == JSN_Identifier) {
                JsRef *r = add_ref(b, e, true, false, JS_NS_ANY);
                r->export_ref = true;
            } else {
                visit(b, e);
            }
            break;
        }
        case JSN_TSNamespaceExportDeclaration:
            break;
        case JSN_Literal:
        case JSN_ThisExpression:
        case JSN_Super:
        case JSN_TemplateElement:
        case JSN_PrivateIdentifier:
        case JSN_JSXText:
        case JSN_JSXEmptyExpression:
        case JSN_EmptyStatement:
        case JSN_DebuggerStatement:
        case JSN_ExportAllDeclaration:
            break;
        case JSN_MetaProperty:
            break;
        case JSN_BreakStatement:
        case JSN_ContinueStatement:
            if (jn_label(n)) label_hit(b, jn_label(n));
            break;
        case JSN_LabeledStatement:
            label_hit(b, jn_label(n));
            visit(b, jn_body(n));
            break;
        case JSN_BlockStatement:
            new_scope(b, JSS_BLOCK, n);
            visit_list(b, jn_body_list(n));
            pop_scope(b);
            break;
        case JSN_StaticBlock:
            new_scope(b, JSS_FUNCTION, n);
            visit_list(b, jn_body_list(n));
            pop_scope(b);
            break;
        case JSN_WithStatement: {
            visit(b, jn_object(n));
            doc->uses_with_or_eval = true;
            JsScope *s = new_scope(b, JSS_WITH, n);
            s->dynamic = true;
            visit(b, jn_body(n));
            pop_scope(b);
            break;
        }
        case JSN_SwitchStatement: {
            visit(b, jn_discriminant(n));
            new_scope(b, JSS_SWITCH, n);
            const JsNodeList cases = jn_cases(n);
            for (uint32_t i = 0; i < cases.count; i++) {
                const JsNode *c = cases.items[i];
                if (!c) continue;
                visit(b, jn_test(c));
                visit_list(b, jn_consequent_list(c));
            }
            pop_scope(b);
            break;
        }
        case JSN_TryStatement: {
            visit(b, jn_block(n));
            const JsNode *h = jn_handler(n);
            if (h) {
                new_scope(b, JSS_CATCH, h);
                if (jn_param(h)) {
                    const PatternInfo info = {JSV_CATCH_PARAM, b->cur, h, -1};
                    declare_pattern(b, jn_param(h), &info, jn_param(h)->type != JSN_Identifier, false, false, NULL);
                }
                visit(b, jn_body(h));
                pop_scope(b);
            }
            visit(b, jn_finalizer(n));
            break;
        }
        case JSN_ForStatement: {
            const JsNode *init = jn_init(n);
            const bool scoped = init && init->type == JSN_VariableDeclaration && !sveq(init->kind, "var");
            if (scoped) new_scope(b, JSS_FOR, n);
            visit(b, init);
            visit(b, jn_test(n));
            visit(b, jn_update(n));
            visit(b, jn_body(n));
            if (scoped) pop_scope(b);
            break;
        }
        case JSN_ForInStatement:
        case JSN_ForOfStatement: {
            const JsNode *left = jn_left(n);
            if (left && left->type == JSN_VariableDeclaration) {
                const bool scoped = !sveq(left->kind, "var");
                if (scoped) new_scope(b, JSS_FOR, n);
                const JsVarKind kind = kind_of(left->kind);
                JsScope *target = scoped ? b->cur : function_scope(b->cur);
                const JsNodeList ds = jn_declarations(left);
                for (uint32_t i = 0; i < ds.count; i++) {
                    const JsNode *d = ds.items[i];
                    if (!d) continue;
                    const PatternInfo info = {kind, target, d, -1};
                    declare_pattern(b, jn_id(d), &info, false, false, false, NULL);
                    mark_pattern_init(b, jn_id(d));
                    visit(b, jn_init(d));
                }
                visit(b, jn_right(n));
                visit(b, jn_body(n));
                if (scoped) pop_scope(b);
            } else {
                assign_target(b, left, false, false);
                visit(b, jn_right(n));
                visit(b, jn_body(n));
            }
            break;
        }
        case JSN_FunctionDeclaration:
            if (jn_id(n)) declare(b, b->cur, jn_id(n), JSV_FUNCTION, n, n, false);
            visit_function(b, n);
            break;
        case JSN_FunctionExpression:
        case JSN_ArrowFunctionExpression:
            visit_function(b, n);
            break;
        case JSN_ClassDeclaration: {
            const bool amb = declared(n);
            if (amb) b->ambient++;
            if (jn_id(n)) declare(b, b->cur, jn_id(n), JSV_CLASS, n, n, false);
            visit_class(b, n);
            if (amb) b->ambient--;
            break;
        }
        case JSN_ClassExpression:
            visit_class(b, n);
            break;
        case JSN_VariableDeclaration: {
            const bool amb = declared(n);
            if (amb) b->ambient++;
            const JsVarKind kind = kind_of(n->kind);
            JsScope *target = kind == JSV_VAR ? function_scope(b->cur) : b->cur;
            const JsNodeList ds = jn_declarations(n);
            for (uint32_t i = 0; i < ds.count; i++) {
                const JsNode *d = ds.items[i];
                if (!d) continue;
                const PatternInfo info = {kind, target, d, -1};
                const JsNode *id = jn_id(d);
                declare_pattern(b, id, &info, false, false, false,
                                id && id->type == JSN_Identifier ? jn_init(d) : NULL);
                if (jn_init(d) && id && id->type != JSN_Identifier) mark_pattern_init(b, id);
                visit(b, jn_init(d));
            }
            if (amb) b->ambient--;
            break;
        }
        case JSN_ImportDeclaration: {
            JsScope *target = jslsp_global(doc);
            const JsNodeList sps = jn_specifiers(n);
            for (uint32_t i = 0; i < sps.count; i++) {
                const JsNode *sp = sps.items[i];
                if (!sp || !jn_local(sp)) continue;
                if (sp->type == JSN_ImportSpecifier && jn_imported(sp) && jn_imported(sp)->start != jn_local(sp)->start)
                    member(b, jn_imported(sp));
                JsVar *v = declare(b, target, jn_local(sp), JSV_IMPORT, sp, NULL, false);
                if (jn_has_ts(n, JS_TS_TYPE_ONLY) || jn_has_ts(sp, JS_TS_TYPE_ONLY)) v->type_only_import = true;
            }
            break;
        }
        case JSN_ExportNamedDeclaration:
            if (jn_declaration(n)) {
                visit(b, jn_declaration(n));
                mark_exported(b, jn_declaration(n));
            }
            if (!jn_source(n)) {
                const JsNodeList sps = jn_specifiers(n);
                for (uint32_t i = 0; i < sps.count; i++) {
                    const JsNode *sp = sps.items[i];
                    if (!sp || !jn_local(sp)) continue;
                    if (jn_local(sp)->type == JSN_Identifier) {
                        JsRef *r = add_ref(b, jn_local(sp), true, false, JS_NS_ANY);
                        r->export_ref = true;
                    }
                    if (jn_exported(sp) && jn_exported(sp)->start != jn_local(sp)->start) member(b, jn_exported(sp));
                }
            }
            break;
        case JSN_ExportDefaultDeclaration: {
            const JsNode *d = jn_declaration(n);
            if (d && d->type == JSN_Identifier) {
                // `export default Name`: whatever Name is, a value or (TypeScript) an interface.
                JsRef *r = add_ref(b, d, true, false, doc->typescript ? JS_NS_ANY : JS_NS_VALUE);
                r->export_ref = doc->typescript;
                break;
            }
            visit(b, d);
            if (d && (d->type == JSN_FunctionDeclaration || d->type == JSN_ClassDeclaration ||
                      d->type == JSN_TSInterfaceDeclaration || d->type == JSN_TSDeclareFunction))
                mark_exported(b, d);
            break;
        }
        case JSN_ObjectExpression: {
            const JsNodeList props = jn_properties(n);
            for (uint32_t i = 0; i < props.count; i++) {
                const JsNode *p = props.items[i];
                if (!p) continue;
                if (p->type != JSN_Property) {
                    visit(b, p);
                    continue;
                }
                if (jn_has(p, JS_FLAG_COMPUTED)) {
                    visit(b, jn_key(p));
                } else if (!jn_has(p, JS_FLAG_SHORTHAND)) {
                    member(b, jn_key(p));
                }
                if (jn_has(p, JS_FLAG_SHORTHAND) && jn_value(p) && jn_value(p)->type == JSN_Identifier) {
                    JsRef *r = add_ref(b, jn_value(p), true, false, JS_NS_VALUE);
                    r->shorthand = true;
                } else {
                    visit(b, jn_value(p));
                }
            }
            break;
        }
        case JSN_MemberExpression:
            visit(b, jn_object(n));
            if (jn_has(n, JS_FLAG_COMPUTED))
                visit(b, jn_property(n));
            else
                member(b, jn_property(n));
            break;
        case JSN_UnaryExpression:
            if (sveq(n->op, "typeof") && jn_argument(n) && jn_argument(n)->type == JSN_Identifier) {
                JsRef *r = add_ref(b, jn_argument(n), true, false, JS_NS_VALUE);
                r->type_of = true;
            } else {
                visit(b, jn_argument(n));
            }
            break;
        case JSN_UpdateExpression:
            if (jn_argument(n) && jn_argument(n)->type == JSN_Identifier) {
                JsRef *r = add_ref(b, jn_argument(n), true, true, JS_NS_VALUE);
                r->for_itself = result_unused(doc, n);
            } else {
                visit(b, jn_argument(n));
            }
            break;
        case JSN_AssignmentExpression: {
            const JsNode *left = jn_left(n);
            const bool compound = !sveq(n->op, "=");
            if (left && left->type == JSN_Identifier) {
                JsRef *r = add_ref(b, left, compound, true, JS_NS_VALUE);
                const bool unused = result_unused(doc, n);
                if (compound) r->for_itself = unused;
                const size_t before = doc->refs.len;
                visit(b, jn_right(n));
                // `x = x + 1;`: the read only feeds x itself.
                if (!compound && unused) {
                    const JsNode *rhs = jn_right(n);
                    if (rhs && (rhs->type == JSN_BinaryExpression || rhs->type == JSN_LogicalExpression)) {
                        for (size_t i = before; i < doc->refs.len; i++) {
                            JsRef *rr = doc->refs.items[i];
                            if (sv_eq(rr->id->str, left->str) && rr->from == b->cur &&
                                (rr->id == jn_left(rhs) || rr->id == jn_right(rhs)))
                                rr->for_itself = true;
                        }
                    }
                }
            } else {
                assign_target(b, left, compound, false);
                visit(b, jn_right(n));
            }
            break;
        }
        case JSN_CallExpression:
        case JSN_NewExpression: {
            const JsNode *callee = jn_callee(n);
            if (callee && callee->type == JSN_Identifier) {
                if (sveq(callee->str, "eval") && n->type == JSN_CallExpression) {
                    doc->uses_with_or_eval = true;
                    for (JsScope *s = b->cur; s; s = s->parent) s->dynamic = true;
                }
            }
            visit(b, callee);
            visit_type(b, jn_typeArguments(n));
            visit_list(b, jn_arguments(n));
            break;
        }
        case JSN_JSXElement: {
            doc->has_jsx = true;
            const JsNode *o = jn_opening(n);
            if (o) {
                jsx_name(b, jn_name(o));
                visit_type(b, jn_typeArguments(o));
                const JsNodeList attrs = jn_attributes(o);
                for (uint32_t i = 0; i < attrs.count; i++) {
                    const JsNode *a = attrs.items[i];
                    if (!a) continue;
                    if (a->type == JSN_JSXAttribute)
                        visit(b, jn_value(a));
                    else
                        visit(b, a);
                }
            }
            visit_list(b, jn_children(n));
            const JsNode *c = jn_closing(n);
            if (c) jsx_name(b, jn_name(c));
            break;
        }
        case JSN_JSXFragment:
            doc->has_jsx = true;
            visit_list(b, jn_children(n));
            break;
        default:
            generic(b, n);
            break;
    }
}

static int cmp_hits(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const JsHit *a = (const JsHit *)pa, *b = (const JsHit *)pb;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    const bool ka = a->var || a->ref, kb = b->var || b->ref;
    if (ka && !kb) return -1;
    if (kb && !ka) return 1;
    return 0;
}

static void resolve(Builder *b) {
    JsLspDoc *doc = b->doc;
    for (size_t i = 0; i < doc->refs.len; i++) {
        JsRef *r = doc->refs.items[i];
        const StrView name = r->id->str;
        for (JsScope *s = r->from; s; s = s->parent) {
            JsVar *v = jslsp_scope_find(s, name);
            if (v && (v->ns & r->ns)) {
                r->var = v;
                array_push(&v->refs, r);
                break;
            }
        }
        if (!r->var) {
            array_push(&doc->through, r);
            if (r->write) umap_insert(&doc->implicit_globals, name, sv_make("", 0));
            // A node script: the global require/module/exports (not a local of that name).
            if (sveq(name, "require") || sveq(name, "module") || sveq(name, "exports")) doc->commonjs = true;
        }
    }
    for (size_t i = 0; i < doc->vars.len; i++) {
        JsVar *v = doc->vars.items[i];
        for (size_t j = 0; j < v->ids.len; j++) {
            const JsNode *id = v->ids.items[j];
            JsHit h;
            memset(&h, 0, sizeof h);
            h.start = id->start;
            h.end = id->end;
            h.node = id;
            h.var = v;
            array_push(&doc->hits, h);
        }
    }
    for (size_t i = 0; i < doc->refs.len; i++) {
        JsRef *r = doc->refs.items[i];
        JsHit h;
        memset(&h, 0, sizeof h);
        h.start = r->id->start;
        h.end = r->id->end;
        h.node = r->id;
        h.var = r->var;
        h.ref = r;
        array_push(&doc->hits, h);
    }
    // A shorthand `{a}` has its key and value over the same range: the reference/declaration wins.
    sort_stable(doc->hits.items, doc->hits.len, sizeof(JsHit), cmp_hits, NULL);
}

static void builder_run(Builder *b) {
    JsLspDoc *doc = b->doc;
    const JsNode *prog = doc->parse.program;
    // A .js file that parses as a module but has no import/export is as likely a CommonJS or
    // browser script (sloppy, top-level names global): only real module syntax makes it one.
    bool module = doc->parse.source_type == JS_SOURCE_MODULE;
    if (module && doc->dialect != JS_LSP_MODULE && prog) {
        module = false;
        const JsNodeList body = jn_body_list(prog);
        for (uint32_t i = 0; i < body.count; i++) {
            const JsNode *s = body.items[i];
            if (s && (s->type == JSN_ImportDeclaration || s->type == JSN_ExportNamedDeclaration ||
                      s->type == JSN_ExportDefaultDeclaration || s->type == JSN_ExportAllDeclaration ||
                      s->type == JSN_TSExportAssignment ||
                      (s->type == JSN_TSImportEqualsDeclaration && jn_moduleReference(s) &&
                       jn_moduleReference(s)->type == JSN_TSExternalModuleReference)))
                module = true;
        }
    }
    JsScope *g = new_scope(b, module ? JSS_MODULE : JSS_GLOBAL, prog);
    g->start = 0;
    g->end = (uint32_t)doc->text.len;
    if (!prog) return;
    g->strict = g->kind == JSS_MODULE || has_use_strict(prog);
    if (doc->dts) b->ambient = 1;
    visit_list(b, jn_body_list(prog));
    resolve(b);
}

static void build_parents(JsLspDoc *doc) {
    if (!doc->parse.program) return;
    JsNodePtrArray stack = ARRAY_INIT;
    JsNodePtrArray kids = ARRAY_INIT;
    array_push(&stack, doc->parse.program);
    while (stack.len) {
        const JsNode *n = array_pop(&stack);
        js_collect_children(n, &kids);
        for (size_t i = 0; i < kids.len; i++) {
            *(const JsNode **)intmap_put(&doc->parent, pk(kids.items[i]), NULL) = n;
            array_push(&stack, kids.items[i]);
        }
    }
    array_free(&stack);
    array_free(&kids);
}

static void split_list_flush(StrList *out, StrView cur) {
    StrView t = trim(cur);
    const size_t colon = sv_find_char(t, ':', 0);
    if (colon != SV_NPOS) t = trim(sv_sub(t, 0, colon));
    if (t.len) strlist_push(out, t);
}

static void split_list(StrList *out, StrView s) {
    size_t start = 0;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == ',' || s.ptr[i] == '\n') {
            split_list_flush(out, sv_sub(s, start, i - start));
            start = i + 1;
        }
    }
    split_list_flush(out, sv_tail(s, start));
}

static bool dir_word(StrView body, const char *w) {
    const size_t n = strlen(w);
    return body.len >= n && memcmp(body.ptr, w, n) == 0 && (body.len == n || is_space(body.ptr[n]));
}

static StrView rest_after(StrView body, const char *w) { return sv_tail(body, strlen(w)); }

static StrList dir_rules(StrView body, const char *w) {
    StrList out = STRLIST_INIT;
    StrList parts = STRLIST_INIT;
    split_list(&parts, rest_after(body, w));
    for (size_t i = 0; i < parts.len; i++) {
        StrView t = str_view(&parts.items[i]);
        const size_t sp = sv_find_char(t, ' ', 0);
        if (sp != SV_NPOS) t = sv_sub(t, 0, sp);
        // A plugin-qualified rule can still name ours: `@typescript-eslint/no-unused-vars`.
        const size_t slash = sv_rfind_char(t, '/');
        if (slash != SV_NPOS) t = sv_tail(t, slash + 1);
        strlist_push(&out, t);
    }
    strlist_free(&parts);
    return out;
}

static bool strlist_eq(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++) {
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    }
    return true;
}

static void push_line_rules(JsDirectives *d, int line, StrList rules) {
    JsRuleListArray *slot = (JsRuleListArray *)intmap_put(&d->lines, (uint64_t)(int64_t)line, NULL);
    array_push(slot, rules);
}

// `/* global a b */` separates by spaces too.
static void add_words(StrMap *set, StrView body, const char *w) {
    StrList parts = STRLIST_INIT;
    split_list(&parts, rest_after(body, w));
    for (size_t k = 0; k < parts.len; k++) {
        const StrView g = str_view(&parts.items[k]);
        size_t i = 0;
        while (i < g.len) {
            while (i < g.len && is_space(g.ptr[i])) i++;
            size_t j = i;
            while (j < g.len && !is_space(g.ptr[j])) j++;
            if (j > i) strmap_put(set, sv_sub(g, i, j - i), NULL);
            i = j;
        }
    }
    strlist_free(&parts);
}

static void read_directives(JsLspDoc *doc) {
    JsDirectives *d = &doc->directives;
    for (size_t ci = 0; ci < doc->parse.comments.len; ci++) {
        const JsComment *c = &doc->parse.comments.items[ci];
        StrView v = trim(c->value);
        if (c->block && v.len && v.ptr[0] == '*') v = trim(sv_tail(v, 1));
        // ` -- reason` ends the directive.
        const size_t dash = sv_find(v, SV_LIT(" --"), 0);
        const StrView body = dash == SV_NPOS ? v : sv_sub(v, 0, dash);
        if (dir_word(body, "eslint-disable-next-line")) {
            push_line_rules(d, jslsp_line_of(doc, c->end) + 1, dir_rules(body, "eslint-disable-next-line"));
        } else if (dir_word(body, "eslint-disable-line")) {
            for (int l = jslsp_line_of(doc, c->start); l <= jslsp_line_of(doc, c->end); l++)
                push_line_rules(d, l, dir_rules(body, "eslint-disable-line"));
        } else if (dir_word(body, "eslint-disable")) {
            JsDirRegion r;
            r.from = c->end;
            r.to = UINT32_MAX;
            r.rules = dir_rules(body, "eslint-disable");
            array_push(&d->regions, r);
        } else if (dir_word(body, "eslint-enable")) {
            StrList rs = dir_rules(body, "eslint-enable");
            for (size_t i = 0; i < d->regions.len; i++) {
                JsDirRegion *r = &d->regions.items[i];
                if (r->to != UINT32_MAX) continue;
                if (rs.len == 0 || strlist_eq(&r->rules, &rs)) r->to = c->start;
            }
            strlist_free(&rs);
        } else if (c->block && (dir_word(body, "global") || dir_word(body, "globals"))) {
            add_words(&d->globals, body, dir_word(body, "global") ? "global" : "globals");
        } else if (c->block && dir_word(body, "exported")) {
            add_words(&d->exported, body, "exported");
        } else if (c->block && dir_word(body, "eslint-env")) {
            StrList es = STRLIST_INIT;
            split_list(&es, rest_after(body, "eslint-env"));
            for (size_t i = 0; i < es.len; i++) strlist_push(&d->envs, str_view(&es.items[i]));
            strlist_free(&es);
        }
    }
}

void jslsp_analyze(JsLspDoc *doc) {
    build_parents(doc);
    read_directives(doc);
    Builder b;
    memset(&b, 0, sizeof b);
    b.doc = doc;
    builder_run(&b);
    array_free(&b.infer_scope);
}

// ---- parsing ----------------------------------------------------------------------------------------------------

static void parse_auto_jsx(JsParseResult *out, StrView src, JsParseOptions o, bool jsx_first) {
    o.jsx = jsx_first;
    JsParseResult a;
    js_parse_auto(&a, src, &o);
    if (!a.has_error) {
        *out = a;
        return;
    }
    o.jsx = !jsx_first;
    JsParseResult b;
    js_parse_auto(&b, src, &o);
    if (!b.has_error) {
        js_parse_result_free(&a);
        *out = b;
        return;
    }
    // Both failed: the one that got further.
    if (b.first_error_offset > a.first_error_offset) {
        js_parse_result_free(&a);
        *out = b;
    } else {
        js_parse_result_free(&b);
        *out = a;
    }
}

static bool ends_with(StrView s, const char *suffix) { return sv_ends_with(s, sv_from_cstr(suffix)); }

JsLspDialectKind js_lsp_dialect_for_path(StrView path) {
    Str lower = str_from(path);
    str_ascii_lower(&lower);
    const StrView p = str_view(&lower);
    JsLspDialectKind r = JS_LSP_AUTO;
    if (ends_with(p, ".mjs")) {
        r = JS_LSP_MODULE;
    } else if (ends_with(p, ".cjs")) {
        r = JS_LSP_SCRIPT;
    } else if (ends_with(p, ".jsx")) {
        r = JS_LSP_JSX;
    } else if (ends_with(p, ".tsx")) {
        r = JS_LSP_TSX;
    } else if (ends_with(p, ".ts") || ends_with(p, ".mts") || ends_with(p, ".cts")) {
        // .d.ts, .d.mts, .d.cts, and TypeScript 5's arbitrary-extension declarations (`x.d.css.ts`).
        size_t slash = SV_NPOS;
        for (size_t i = p.len; i-- > 0;) {
            if (p.ptr[i] == '/' || p.ptr[i] == '\\') {
                slash = i;
                break;
            }
        }
        const StrView base = slash == SV_NPOS ? p : sv_tail(p, slash + 1);
        r = sv_find(base, SV_LIT(".d."), 0) != SV_NPOS ? JS_LSP_DTS : JS_LSP_TS;
    }
    str_free(&lower);
    return r;
}

const JsDtsModule *jslsp_dts_module(const JsLspDoc *doc, StrView specifier) {
    const JsDtsModule *const *slot = (const JsDtsModule *const *)strmap_get(&doc->dts_modules, specifier);
    if (slot) return *slot;
    Str path = STR_INIT;
    js_dts_resolve(&path, str_view(&doc->path), specifier);
    const JsDtsModule *mod = js_dts_load(str_view(&path));
    str_free(&path);
    JsLspDoc *mut = (JsLspDoc *)doc;  // the cache was `mutable`
    *(const JsDtsModule **)strmap_put(&mut->dts_modules, specifier, NULL) = mod;
    return mod;
}

JsLspDoc *js_lsp_analyze(const StrView *lines, size_t n, JsLspDialectKind dialect, StrView path) {
    JsLspDoc *doc = (JsLspDoc *)xcalloc(1, sizeof *doc);
    doc->lint = true;
    doc->dialect = dialect;
    js_parse_result_init(&doc->parse);
    umap_init(&doc->implicit_globals);
    intmap_init(&doc->parent, sizeof(const JsNode *));
    intmap_init(&doc->decl_var, sizeof(JsVar *));
    intmap_init(&doc->id_ref, sizeof(JsRef *));
    intmap_init(&doc->directives.lines, sizeof(JsRuleListArray));
    strmap_init(&doc->directives.globals, 1);
    strmap_init(&doc->directives.exported, 1);
    strmap_init(&doc->dts_modules, sizeof(const JsDtsModule *));
    doc->path = str_from(path);
    for (size_t i = 0; i < n; i++) strlist_push(&doc->lines, lines[i]);
    if (doc->lines.len == 0) strlist_push(&doc->lines, sv_make("", 0));
    for (size_t i = 0; i < doc->lines.len; i++) {
        array_push(&doc->line_starts, (int)doc->text.len + (i ? 1 : 0));
        if (i) str_push(&doc->text, '\n');
        str_append(&doc->text, str_view(&doc->lines.items[i]));
    }
    const StrView text = str_view(&doc->text);
    JsParseOptions o;
    js_parse_options_init(&o);
    o.allow_hash_bang = 1;
    switch (dialect) {
        case JS_LSP_MODULE:
        case JS_LSP_SCRIPT:
            o.source_type = dialect == JS_LSP_MODULE ? JS_SOURCE_MODULE : JS_SOURCE_SCRIPT;
            if (dialect == JS_LSP_MODULE) o.jsx = false;
            js_parse(&doc->parse, text, &o);
            if (doc->parse.has_error) {
                o.jsx = true;
                JsParseResult j;
                js_parse(&j, text, &o);
                if (!j.has_error) {
                    js_parse_result_free(&doc->parse);
                    doc->parse = j;
                } else {
                    js_parse_result_free(&j);
                }
            }
            break;
        case JS_LSP_JSX:
            parse_auto_jsx(&doc->parse, text, o, true);
            break;
        case JS_LSP_TS:
        case JS_LSP_TSX:
        case JS_LSP_DTS:
            // TypeScript: the source type does not matter to tsc's parser (import/export parse
            // anywhere); whether the file is a module is decided by what it contains (builder_run).
            doc->typescript = true;
            doc->dts = dialect == JS_LSP_DTS;
            o.typescript = true;
            o.jsx = dialect == JS_LSP_TSX;
            o.dts = doc->dts;
            o.source_type = JS_SOURCE_MODULE;
            js_parse(&doc->parse, text, &o);
            break;
        case JS_LSP_AUTO:
        default:
            parse_auto_jsx(&doc->parse, text, o, false);
            break;
    }
    jslsp_analyze(doc);
    // Load (or take from the cache) the declaration file of every module loaded by name:
    // `require("x")` (node's own `require`, not a local one) and `import ... from "x"`.
    if (doc->parse.program && !doc->dts) {
        JsNodePtrArray stack = ARRAY_INIT;
        JsNodePtrArray kids = ARRAY_INIT;
        array_push(&stack, doc->parse.program);
        while (stack.len) {
            const JsNode *nd = array_pop(&stack);
            const JsNode *src = NULL;
            if (nd->type == JSN_ImportDeclaration) {
                src = jn_source(nd);
            } else if (nd->type == JSN_CallExpression && jn_callee(nd) && jn_callee(nd)->type == JSN_Identifier &&
                       sveq(jn_callee(nd)->str, "require") && jn_arguments(nd).count == 1) {
                const JsRef *r = jslsp_id_ref(doc, jn_callee(nd));
                if (!r || !r->var) src = jn_arguments(nd).items[0];
            }
            if (src && src->type == JSN_Literal && src->lit == JS_LIT_STRING) {
                jslsp_dts_module(doc, src->str2);
                continue;
            }
            js_collect_children(nd, &kids);
            for (size_t i = 0; i < kids.len; i++) array_push(&stack, kids.items[i]);
        }
        array_free(&stack);
        array_free(&kids);
    }
    return doc;
}

void js_lsp_doc_free(JsLspDoc *doc) {
    if (!doc) return;
    for (size_t i = 0; i < doc->scopes.len; i++) {
        JsScope *s = doc->scopes.items[i];
        array_free(&s->kids);
        array_free(&s->vars);
        strmap_free(&s->names);
        free(s);
    }
    array_free(&doc->scopes);
    for (size_t i = 0; i < doc->vars.len; i++) {
        JsVar *v = doc->vars.items[i];
        array_free(&v->ids);
        array_free(&v->refs);
        free(v);
    }
    array_free(&doc->vars);
    for (size_t i = 0; i < doc->refs.len; i++) free(doc->refs.items[i]);
    array_free(&doc->refs);
    array_free(&doc->through);
    umap_free(&doc->implicit_globals);
    intmap_free(&doc->parent);
    intmap_free(&doc->decl_var);
    intmap_free(&doc->id_ref);
    array_free(&doc->hits);
    JsDirectives *d = &doc->directives;
    for (size_t i = 0; i < d->regions.len; i++) strlist_free(&d->regions.items[i].rules);
    array_free(&d->regions);
    for (size_t i = 0; i < intmap_len(&d->lines); i++) {
        JsRuleListArray *a = (JsRuleListArray *)intmap_value_at(&d->lines, i);
        for (size_t j = 0; j < a->len; j++) strlist_free(&a->items[j]);
        array_free(a);
    }
    intmap_free(&d->lines);
    strmap_free(&d->globals);
    strmap_free(&d->exported);
    strlist_free(&d->envs);
    for (size_t i = 0; i < strmap_len(&doc->dts_modules); i++)
        js_dts_module_release(*(const JsDtsModule **)strmap_value_at(&doc->dts_modules, i));
    strmap_free(&doc->dts_modules);
    str_free(&doc->path);
    js_parse_result_free(&doc->parse);
    str_free(&doc->text);
    strlist_free(&doc->lines);
    array_free(&doc->line_starts);
    free(doc);
}

// ---- vocabulary ------------------------------------------------------------------------------------------------

typedef struct ApiIndexData {
    StrMap by_name;  // -> const JsLspApi *
    StrMap members;  // owner -> JsApiPtrArray
    JsApiPtrArray globals;
} ApiIndexData;

static const ApiIndexData *api_index(void) {
    static ApiIndexData data;
    static bool ready = false;
    if (ready) return &data;
    strmap_init(&data.by_name, sizeof(const JsLspApi *));
    strmap_init(&data.members, sizeof(JsApiPtrArray));
    size_t n = 0;
    const JsLspApi *t = JsLspApiTable(&n);
    for (size_t i = 0; i < n; i++) {
        const StrView name = sv_from_cstr(t[i].name);
        bool added = false;
        const JsLspApi **slot = (const JsLspApi **)strmap_put(&data.by_name, name, &added);
        if (added) *slot = &t[i];  // emplace: the first one wins
        const size_t dot = sv_rfind_char(name, '.');
        if (dot == SV_NPOS) {
            array_push(&data.globals, &t[i]);
        } else {
            JsApiPtrArray *m = (JsApiPtrArray *)strmap_put(&data.members, sv_sub(name, 0, dot), NULL);
            array_push(m, &t[i]);
        }
    }
    ready = true;
    return &data;
}

const JsLspApi *jslsp_find_api(StrView name) {
    const JsLspApi *const *a = (const JsLspApi *const *)strmap_get(&api_index()->by_name, name);
    return a ? *a : NULL;
}

const JsApiPtrArray *jslsp_api_members(StrView owner) {
    static const JsApiPtrArray kNone = ARRAY_INIT;
    const JsApiPtrArray *m = (const JsApiPtrArray *)strmap_get(&api_index()->members, owner);
    return m ? m : &kNone;
}

const JsApiPtrArray *jslsp_api_globals(void) { return &api_index()->globals; }

bool jslsp_is_host_global(StrView name) {
    static const char *const kNames[] = {
        // the language (some are not in lib.d.ts as values)
        "undefined", "globalThis", "Infinity", "NaN", "arguments", "eval",
        // node
        "require", "module", "exports", "__dirname", "__filename", "process", "Buffer", "global", "setImmediate",
        "clearImmediate", "queueMicrotask", "structuredClone",
        // test runners: jest, vitest, mocha, jasmine, qunit, node:test, cypress, playwright, ava
        "describe", "it", "test", "expect", "jest", "vi", "beforeEach", "afterEach", "beforeAll", "afterAll",
        "before", "after", "context", "suite", "setup", "teardown", "suiteSetup", "suiteTeardown", "xit",
        "xdescribe", "xtest", "fit", "fdescribe", "pending", "fail", "spyOn", "jasmine", "assert", "sinon", "chai",
        "should", "cy", "Cypress", "QUnit", "browser", "page",
        // bundlers, AMD, workers, extensions, other runtimes
        "__DEV__", "__webpack_require__", "__webpack_public_path__", "__non_webpack_require__", "define",
        "requirejs", "importScripts", "chrome", "Deno", "Bun", "WScript", "ActiveXObject", "Packages", "java",
        // jQuery
        "$", "jQuery",
    };
    for (size_t i = 0; i < sizeof kNames / sizeof kNames[0]; i++) {
        if (sveq(name, kNames[i])) return true;
    }
    return false;
}

Str jslsp_type_name_of(StrView t) {
    // The first member of a union that is not null/undefined.
    StrList parts = STRLIST_INIT;
    int depth = 0;
    size_t start = 0;
    for (size_t i = 0; i < t.len; i++) {
        const char c = t.ptr[i];
        if (c == '<' || c == '(' || c == '[' || c == '{') depth++;
        if (c == '>' || c == ')' || c == ']' || c == '}') depth--;
        if (depth == 0 && (c == '|' || c == '&')) {
            strlist_push(&parts, trim(sv_sub(t, start, i - start)));
            start = i + 1;
        }
    }
    strlist_push(&parts, trim(sv_tail(t, start)));
    Str out = STR_INIT;
    for (size_t k = 0; k < parts.len; k++) {
        StrView p = str_view(&parts.items[k]);
        if (p.len == 0 || sveq(p, "null") || sveq(p, "undefined") || sveq(p, "void")) continue;
        if (p.len > 2 && sv_ends_with(p, SV_LIT("[]"))) {
            out = str_from_cstr("Array");
            break;
        }
        if (sv_starts_with(p, SV_LIT("readonly "))) p = sv_tail(p, 9);
        const char c0 = p.len ? p.ptr[0] : '\0';
        if (c0 == '(' || c0 == '{' || c0 == '"' || c0 == '\'' || c0 == '`') break;
        const size_t lt = sv_find_char(p, '<', 0);
        if (lt != SV_NPOS) p = sv_sub(p, 0, lt);
        if (sveq(p, "string")) {
            out = str_from_cstr("String");
        } else if (sveq(p, "number")) {
            out = str_from_cstr("Number");
        } else if (sveq(p, "boolean")) {
            out = str_from_cstr("Boolean");
        } else if (sveq(p, "bigint")) {
            out = str_from_cstr("BigInt");
        } else if (sveq(p, "symbol")) {
            out = str_from_cstr("Symbol");
        } else if (sveq(p, "any") || sveq(p, "unknown") || sveq(p, "object") || sveq(p, "never") ||
                   sveq(p, "this")) {
            // nothing
        } else if (!jslsp_is_identifier_name(p)) {
            // nothing
        } else if (p.len == 1) {
            // a type parameter: T, U
        } else {
            out = str_from(p);
        }
        break;
    }
    strlist_free(&parts);
    return out;
}

// The return type of a TypeScript signature's first overload.
Str jslsp_return_type_of(StrView sig) {
    const size_t nl = sv_find_char(sig, '\n', 0);
    if (nl != SV_NPOS) sig = sv_sub(sig, 0, nl);
    size_t i = 0;
    if (i < sig.len && sig.ptr[i] == '<') {
        int d = 0;
        for (; i < sig.len; i++) {
            if (sig.ptr[i] == '<') d++;
            if (sig.ptr[i] == '>' && (i == 0 || sig.ptr[i - 1] != '=') && --d == 0) {
                i++;
                break;
            }
        }
    }
    if (i >= sig.len || sig.ptr[i] != '(') return str_empty();
    int d = 0;
    for (; i < sig.len; i++) {
        const char c = sig.ptr[i];
        if (c == '(' || c == '[' || c == '{') d++;
        if (c == ')' || c == ']' || c == '}') {
            if (--d == 0) break;
        }
    }
    if (i + 2 >= sig.len || sig.ptr[i + 1] != ':') return str_empty();
    return jslsp_type_name_of(sv_tail(sig, i + 2));
}

static bool is_local(const JsLspDoc *doc, const JsNode *id) {
    const JsRef *r = jslsp_id_ref(doc, id);
    return r && r->var;
}

// FindApi(a + "." + b) / FindApi(a + ".prototype." + b).
static const JsLspApi *find_api2(StrView a, const char *mid, StrView b) {
    Str k = str_from(a);
    str_append_cstr(&k, mid);
    str_append(&k, b);
    const JsLspApi *r = jslsp_find_api(str_view(&k));
    str_free(&k);
    return r;
}

Str jslsp_infer_type(const JsLspDoc *doc, const JsNode *e, int depth) {
    if (!e || depth > 8) return str_empty();
    switch (e->type) {
        case JSN_Literal:
            switch (e->lit) {
                case JS_LIT_STRING:
                    return str_from_cstr("String");
                case JS_LIT_NUMBER:
                    return str_from_cstr("Number");
                case JS_LIT_BOOL:
                    return str_from_cstr("Boolean");
                case JS_LIT_REGEXP:
                    return str_from_cstr("RegExp");
                case JS_LIT_BIGINT:
                    return str_from_cstr("BigInt");
                default:
                    return str_empty();
            }
        case JSN_TemplateLiteral:
            return str_from_cstr("String");
        case JSN_ArrayExpression:
            return str_from_cstr("Array");
        case JSN_ObjectExpression:
            return str_from_cstr("Object");
        case JSN_FunctionExpression:
        case JSN_ArrowFunctionExpression:
            return str_from_cstr("Function");
        case JSN_ParenthesizedExpression:
        case JSN_ChainExpression:
            return jslsp_infer_type(doc, jn_expression(e), depth + 1);
        case JSN_AwaitExpression:
            return str_empty();
        case JSN_NewExpression: {
            const JsNode *c = jn_callee(e);
            if (c && c->type == JSN_Identifier) {
                const JsRef *r = jslsp_id_ref(doc, c);
                const JsVar *v = r ? r->var : NULL;
                if (v && (v->kind == JSV_CLASS || v->kind == JSV_IMPORT || v->kind == JSV_FUNCTION))
                    return str_from(c->str);
                if (!v && jslsp_find_api(c->str)) return str_from(c->str);
            }
            return str_empty();
        }
        case JSN_Identifier: {
            const JsRef *r = jslsp_id_ref(doc, e);
            const JsVar *v = r ? r->var : NULL;
            if (!v) {
                // A declaring identifier stands for its variable too.
                v = jslsp_decl_var(doc, e);
            }
            if (v) {
                // TypeScript: the declared type, when it names one (`s: string`, `el: HTMLElement`).
                if (v->ids.len && jn_typeAnnotation(v->ids.items[0])) {
                    const JsNode *a = jn_typeAnnotation(v->ids.items[0]);
                    const JsNode *t = jn_typeAnnotation(a);
                    if (t) {
                        Str n = jslsp_type_name_of(jslsp_slice(doc, t->start, t->end));
                        if (n.len) return n;
                        str_free(&n);
                    }
                }
                if (v->init && (v->kind == JSV_CONST || v->kind == JSV_LET || v->kind == JSV_VAR))
                    return jslsp_infer_type(doc, v->init, depth + 1);
                return str_empty();
            }
            const JsLspApi *a = jslsp_find_api(e->str);
            if (a && (strcmp(a->kind, "variable") == 0 || strcmp(a->kind, "property") == 0))
                return jslsp_type_name_of(sv_from_cstr(a->signature));
            return str_empty();
        }
        case JSN_CallExpression: {
            const JsNode *c = jn_callee(e);
            if (!c) return str_empty();
            if (c->type == JSN_Identifier) {
                if (is_local(doc, c)) return str_empty();
                const JsLspApi *a = jslsp_find_api(c->str);
                return a ? jslsp_return_type_of(sv_from_cstr(a->signature)) : str_empty();
            }
            if (c->type == JSN_MemberExpression && !jn_has(c, JS_FLAG_COMPUTED) && jn_property(c)) {
                // Statics of a global (`Array.from`), else the receiver's prototype.
                const JsNode *o = jn_object(c);
                if (o && o->type == JSN_Identifier && !is_local(doc, o)) {
                    const JsLspApi *a = find_api2(o->str, ".", jn_property(c)->str);
                    if (a) return jslsp_return_type_of(sv_from_cstr(a->signature));
                }
                Str t = jslsp_infer_type(doc, o, depth + 1);
                if (t.len == 0) {
                    str_free(&t);
                    return str_empty();
                }
                const JsLspApi *a = find_api2(str_view(&t), ".prototype.", jn_property(c)->str);
                str_free(&t);
                if (a) return jslsp_return_type_of(sv_from_cstr(a->signature));
            }
            return str_empty();
        }
        case JSN_MemberExpression: {
            if (jn_has(e, JS_FLAG_COMPUTED) || !jn_property(e)) return str_empty();
            const JsNode *o = jn_object(e);
            const StrView prop = jn_property(e)->str;
            if (o && o->type == JSN_Identifier && !is_local(doc, o)) {
                const JsLspApi *a = find_api2(o->str, ".", prop);
                if (a) return jslsp_type_name_of(sv_from_cstr(a->signature));
            }
            Str t = jslsp_infer_type(doc, o, depth + 1);
            if (t.len == 0) {
                str_free(&t);
                return str_empty();
            }
            const JsLspApi *a = find_api2(str_view(&t), ".prototype.", prop);
            str_free(&t);
            if (a && strcmp(a->kind, "property") == 0) return jslsp_type_name_of(sv_from_cstr(a->signature));
            return str_empty();
        }
        case JSN_ConditionalExpression:
            return jslsp_infer_type(doc, jn_consequent(e), depth + 1);
        case JSN_LogicalExpression:
            return jslsp_infer_type(doc, jn_right(e), depth + 1);
        case JSN_BinaryExpression: {
            const StrView op = e->op;
            if (sveq(op, "+")) {
                Str l = jslsp_infer_type(doc, jn_left(e), depth + 1);
                Str r = jslsp_infer_type(doc, jn_right(e), depth + 1);
                const StrView lv = str_view(&l), rv = str_view(&r);
                Str out = str_empty();
                if (sveq(lv, "String") || sveq(rv, "String"))
                    out = str_from_cstr("String");
                else if (sveq(lv, "Number") && sveq(rv, "Number"))
                    out = str_from_cstr("Number");
                str_free(&l);
                str_free(&r);
                return out;
            }
            if (sveq(op, "==") || sveq(op, "===") || sveq(op, "!=") || sveq(op, "!==") || sveq(op, "<") ||
                sveq(op, ">") || sveq(op, "<=") || sveq(op, ">=") || sveq(op, "in") || sveq(op, "instanceof"))
                return str_from_cstr("Boolean");
            return str_from_cstr("Number");
        }
        default:
            return str_empty();
    }
}
