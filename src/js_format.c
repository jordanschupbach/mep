// mep's JavaScript formatter driver: Prettier 3.6.2's main/core.js
// (BOM, end-of-line normalisation), parse/acorn.js and
// parse/postprocess/*.js, then printing, then the self-check. See
// js_format.h. Also the printer's plumbing (js_format_internal.h):
// construction, synthetic nodes, arena lists and strings.

#include "js_format.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "js_format_internal.h"

// ---------------------------------------------------------------- options, result

void js_format_options_init(JsFormatOptions *o) {
    o->width = 80;
    o->indent = 2;
    o->use_tabs = false;
    o->semi = true;
    o->single_quote = false;
    o->jsx_single_quote = false;
    o->bracket_spacing = true;
    o->bracket_same_line = false;
    o->arrow_parens_always = true;
    o->trailing_comma_all = true;
    o->jsx = true;
    o->typescript = false;
    o->dts = false;
    o->verify = true;
    o->max_depth = 500;
}

void js_format_result_free(JsFormatResult *r) {
    str_free(&r->text);
    str_free(&r->error);
    r->ok = false;
    r->error_line = 0;
}

// ---------------------------------------------------------------- printer plumbing

void jsf_printer_init(JsfPrinter *pr, StrView text, const JsFormatOptions *opts, JsfDocArena *a) {
    pr->opts = opts;
    pr->a = a;
    pr->text = text;
    pr->print_calls = 0;
    pr->print_limit = SIZE_MAX;
    pr->abort = JSF_ABORT_NONE;
    pr->unsupported = NULL;
    pr->bailout = false;
    pr->stack.items = NULL;
    pr->stack.len = pr->stack.cap = 0;
    intmap_init(&pr->comments_of, sizeof(JsfComments *));
    intmap_init(&pr->parenthesized, sizeof(bool));
    intmap_init(&pr->cache, sizeof(JsfDoc *));
    intmap_init(&pr->heritage_ids, sizeof(JsfGroupId));
    intmap_init(&pr->type_params_ids, sizeof(JsfGroupId));
    intmap_init(&pr->prettier_ignore, sizeof(bool));
    intmap_init(&pr->child_cache, sizeof(JsfNodes *));
    pr->all_comments.items = NULL;
    pr->all_comments.len = pr->all_comments.cap = 0;
    arena_init(&pr->synthetic);
    pr->in_jest_each = false;
}

void jsf_printer_free(JsfPrinter *pr) {
    // comments_of's lists are heap (jsf_comments_push), each JsfComments too.
    for (size_t i = 0; i < intmap_len(&pr->comments_of); i++) {
        JsfComments *cs = *(JsfComments **)intmap_value_at(&pr->comments_of, i);
        if (cs) {
            free(cs->items);
            free(cs);
        }
    }
    intmap_free(&pr->comments_of);
    intmap_free(&pr->parenthesized);
    intmap_free(&pr->cache);
    intmap_free(&pr->heritage_ids);
    intmap_free(&pr->type_params_ids);
    intmap_free(&pr->prettier_ignore);
    intmap_free(&pr->child_cache);  // the lists live in the doc arena
    array_free(&pr->stack);
    array_free(&pr->all_comments);
    arena_free(&pr->synthetic);
}

JsNode *jsf_synthetic_node(JsfPrinter *pr) {
    JsNode *n = (JsNode *)arena_calloc(&pr->synthetic, 1, sizeof(JsNode));
    n->loc_start.line = 1;
    n->loc_end.line = 1;
    return n;
}

JsNodeList *jsf_synthetic_list(JsfPrinter *pr, JsNode *const *items, size_t n) {
    JsNodeList *l = (JsNodeList *)arena_calloc(&pr->synthetic, 1, sizeof(JsNodeList));
    if (n) {
        l->items = (JsNode **)arena_alloc(&pr->synthetic, xmul(n, sizeof(JsNode *)));
        memcpy(l->items, items, n * sizeof(JsNode *));
    }
    l->count = (uint32_t)n;
    return l;
}

// Room for one more element in an arena-grown list (old storage is left in the arena).
static void *arena_grow(Arena *mem, void *items, size_t len, size_t *cap, size_t elem) {
    if (len < *cap) return items;
    const size_t ncap = *cap ? *cap * 2 : 8;
    void *grown = arena_alloc(mem, xmul(ncap, elem));
    if (len) memcpy(grown, items, len * elem);
    *cap = ncap;
    return grown;
}

void jsf_nodes_push(JsfPrinter *pr, JsfNodes *v, JsNode *n) {
    v->items = (JsNode **)arena_grow(&pr->a->mem, v->items, v->len, &v->cap, sizeof(JsNode *));
    v->items[v->len++] = n;
}

void jsf_comments_push(JsfComments *v, JsfComment *c) { array_push(v, c); }

void jsf_comments_push_tmp(JsfPrinter *pr, JsfComments *v, JsfComment *c) {
    v->items = (JsfComment **)arena_grow(&pr->a->mem, v->items, v->len, &v->cap, sizeof(JsfComment *));
    v->items[v->len++] = c;
}

StrView jsf_printf(JsfPrinter *pr, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    char *buf = (char *)arena_alloc(&pr->a->mem, (size_t)n + 1);
    vsnprintf(buf, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return sv_make(buf, (size_t)n);
}

StrView jsf_strdup(JsfPrinter *pr, StrView s) {
    return sv_make(arena_strndup(&pr->a->mem, s.len ? s.ptr : "", s.len), s.len);
}

StrView jsf_cat(JsfPrinter *pr, int n, ...) {
    va_list ap, ap2;
    va_start(ap, n);
    va_copy(ap2, ap);
    size_t total = 0;
    for (int i = 0; i < n; i++) total += va_arg(ap, StrView).len;
    va_end(ap);
    char *buf = (char *)arena_alloc(&pr->a->mem, total + 1);
    size_t at = 0;
    for (int i = 0; i < n; i++) {
        const StrView s = va_arg(ap2, StrView);
        if (s.len) memcpy(buf + at, s.ptr, s.len);
        at += s.len;
    }
    va_end(ap2);
    buf[total] = '\0';
    return sv_make(buf, total);
}

JsfDoc *jsf_S(JsfPrinter *pr, const char *lit) { return jdoc_str(pr->a, sv_from_cstr(lit)); }

JsfDoc *jsf_Sv(JsfPrinter *pr, StrView s) { return jdoc_str(pr->a, s); }

bool jsf_HasLabel(const JsfDoc *d, uint32_t bit) { return d && d->kind == JSF_DOC_LABEL && (d->label & bit); }

// ---------------------------------------------------------------- driver helpers

// node's readFileSync(f, "utf8"): ill-formed sequences become U+FFFD.
static void SanitizeUtf8(Str *out, StrView s) {
    str_reserve(out, s.len);
    size_t i = 0;
    const size_t n = s.len;
    while (i < n) {
        const unsigned char b = (unsigned char)s.ptr[i];
        if (b < 0x80) {
            str_push(out, (char)b);
            i++;
            continue;
        }
        int need = 0;
        unsigned char lo = 0x80, hi = 0xBF;
        if (b >= 0xC2 && b <= 0xDF) {
            need = 1;
        } else if (b >= 0xE0 && b <= 0xEF) {
            need = 2;
            if (b == 0xE0) lo = 0xA0;
            if (b == 0xED) hi = 0x9F;
        } else if (b >= 0xF0 && b <= 0xF4) {
            need = 3;
            if (b == 0xF0) lo = 0x90;
            if (b == 0xF4) hi = 0x8F;
        } else {
            str_append(out, SV_LIT("\xEF\xBF\xBD"));
            i++;
            continue;
        }
        size_t j = i + 1;
        int got = 0;
        bool bad = false;
        while (got < need) {
            if (j >= n) {
                bad = true;
                break;
            }
            const unsigned char c = (unsigned char)s.ptr[j];
            const unsigned char l = got == 0 ? lo : 0x80;
            const unsigned char h = got == 0 ? hi : 0xBF;
            if (c < l || c > h) {
                bad = true;
                break;
            }
            j++;
            got++;
        }
        if (bad) {
            str_append(out, SV_LIT("\xEF\xBF\xBD"));
            i = j;
            continue;
        }
        str_append_n(out, s.ptr + i, j - i);
        i = j;
    }
}

static bool IsAllJsWhitespace(StrView s) { return jsf_TrimJs(s).len == 0; }

static int LineOf(StrView text, uint32_t offset) {
    int line = 1;
    for (size_t i = 0; i < offset && i < text.len; i++) {
        if (text.ptr[i] == '\n') line++;
    }
    return line;
}

// parse/acorn.js: module (imports anywhere), then script. parse/typescript.js
// (typescript-estree): one parse, the dialect from the file name. `out` is
// initialised here.
static void ParseLikePrettier(JsParseResult *out, StrView text, const JsFormatOptions *opts, bool preserve_parens) {
    JsParseOptions o;
    js_parse_options_init(&o);
    o.jsx = opts->jsx;
    if (opts->typescript) {
        o.typescript = true;
        o.dts = opts->dts;
        o.recover = false;
        o.source_type = JS_SOURCE_MODULE;
        o.allow_import_export_everywhere = true;
        o.allow_return_outside_function = true;
        o.allow_super_outside_method = true;
        o.check_private_fields = false;
        js_parse(out, text, &o);
        return;
    }
    o.preserve_parens = preserve_parens;
    o.allow_return_outside_function = true;
    o.allow_super_outside_method = true;
    o.check_private_fields = false;
    o.recover = false;
    o.source_type = JS_SOURCE_MODULE;
    o.allow_import_export_everywhere = true;
    js_parse(out, text, &o);
    if (!out->has_error) return;
    o.source_type = JS_SOURCE_SCRIPT;
    o.allow_import_export_everywhere = false;
    JsParseResult s;
    js_parse(&s, text, &o);
    if (!s.has_error) {
        js_parse_result_free(out);
        *out = s;
        return;
    }
    js_parse_result_free(&s);
}

typedef struct DepthEntry {
    JsNode *n;
    size_t d;
} DepthEntry;

// Iterative AST depth.
static size_t TreeDepth(JsNode *root, size_t cap) {
    ARRAY(DepthEntry) stack = ARRAY_INIT;
    array_push(&stack, ((DepthEntry){root, 1}));
    size_t max = 0;
    JsNodePtrArray kids = {NULL, 0, 0};
    while (stack.len) {
        const DepthEntry e = array_pop(&stack);
        if (!e.n) continue;
        if (e.d > max) max = e.d;
        if (max > cap) break;
        js_collect_children(e.n, &kids);
        for (size_t i = 0; i < kids.len; i++) array_push(&stack, ((DepthEntry){kids.items[i], e.d + 1}));
    }
    array_free(&stack);
    array_free(&kids);
    return max;
}

static size_t CountNodes(JsNode *root) {
    size_t count = 0;
    JsNodePtrArray stack = {NULL, 0, 0};
    array_push(&stack, root);
    JsNodePtrArray kids = {NULL, 0, 0};
    while (stack.len) {
        JsNode *n = array_pop(&stack);
        if (!n) continue;
        count++;
        js_collect_children(n, &kids);
        for (size_t i = 0; i < kids.len; i++) array_push(&stack, kids.items[i]);
    }
    array_free(&stack);
    array_free(&kids);
    return count;
}

// ---------------------------------------------------------------- postprocess

typedef struct Postprocess {
    StrView text;
    JsfPrinter *printer;  // its synthetic storage holds the rebalanced nodes
    ARRAY(uint32_t) type_cast_ends;
} Postprocess;

static bool IsUnbalanced(const JsNode *n) {
    return n->type == JSN_LogicalExpression && jn_right(n)->type == JSN_LogicalExpression &&
           sv_eq(n->op, jn_right(n)->op);
}

static JsNode *Rebalance(Postprocess *pp, JsNode *n) {
    while (IsUnbalanced(n)) {
        JsNode *r = jn_right(n);
        JsNode *left = jsf_synthetic_node(pp->printer);
        left->type = JSN_LogicalExpression;
        left->op = n->op;
        jn_left(left) = jn_left(n);
        jn_right(left) = jn_left(r);
        left->start = jn_left(n)->start;
        left->end = jn_left(r)->end;
        JsNode *new_left = Rebalance(pp, left);
        JsNode *top = jsf_synthetic_node(pp->printer);
        top->type = JSN_LogicalExpression;
        top->op = n->op;
        jn_left(top) = new_left;
        jn_right(top) = jn_right(r);
        top->start = n->start;
        top->end = n->end;
        n = top;
    }
    return n;
}

static void VisitList(Postprocess *pp, JsNodeList *l);

// Returns the replacement for n (post-order, like visitNode).
static JsNode *Visit(Postprocess *pp, JsNode *n) {
    if (!n) return n;
    for (int i = 0; i < 4; i++) n->kid[i] = Visit(pp, n->kid[i]);
    for (int i = 0; i < 2; i++) VisitList(pp, &n->list[i]);
    for (int i = 0; i < 4; i++) n->ts[i] = Visit(pp, n->ts[i]);
    for (int i = 0; i < 2; i++) VisitList(pp, &n->tslist[i]);
    switch ((JsNodeType)n->type) {
        case JSN_TSUnionType:
        case JSN_TSIntersectionType:
            if (jn_types(n).count == 1) return jn_types(n).items[0];
            break;
        case JSN_ParenthesizedExpression: {
            const uint32_t start = n->start;
            bool keep = false;
            uint32_t prev_end = 0;
            bool have = false;
            for (size_t i = 0; i < pp->type_cast_ends.len; i++) {
                const uint32_t e = pp->type_cast_ends.items[i];
                if (e <= start) {
                    prev_end = e;
                    have = true;
                }
            }
            if (have && prev_end) keep = jsf_TrimJs(sv_sub(pp->text, prev_end, start - prev_end)).len == 0;
            if (!keep) {
                jsf_SetParenthesized(pp->printer, jn_expression(n));
                return jn_expression(n);
            }
            break;
        }
        case JSN_LogicalExpression:
            if (IsUnbalanced(n)) return Rebalance(pp, n);
            break;
        case JSN_VariableDeclaration: {
            const JsNodeList *ds = &jn_declarations(n);
            if (ds->count) {
                const JsNode *last = ds->items[ds->count - 1];
                if (jn_init(last) && (last->end >= pp->text.len || pp->text.ptr[last->end] != ';')) n->end = last->end;
            }
            break;
        }
        default:
            break;
    }
    return n;
}

static void VisitList(Postprocess *pp, JsNodeList *l) {
    for (uint32_t i = 0; i < l->count; i++) l->items[i] = Visit(pp, l->items[i]);
}

// ---------------------------------------------------------------- self-check

typedef ARRAY(const JsNode *) ConstNodes;
typedef ARRAY(StrView) Views;

typedef struct Compare {
    Str why;
    size_t budget;
} Compare;

static bool Fail(Compare *cmp, const JsNode *a, const char *what) {
    if (cmp->why.len == 0) {
        str_appendf(&cmp->why, "output AST differs (%s at %s)", what, a ? js_node_type_name(a->type) : "null");
    }
    return false;
}

static void LogicalOperands(const JsNode *n, StrView op, ConstNodes *out) {
    if (n->type == JSN_LogicalExpression && sv_eq(n->op, op)) {
        LogicalOperands(jn_left(n), op, out);
        LogicalOperands(jn_right(n), op, out);
    } else {
        array_push(out, n);
    }
}

// KeyString: the key as a string, in `buf` when it has to be made.
typedef struct KeyStr {
    char buf[72];
    StrView v;
} KeyStr;

static void KeyString(const JsNode *k, KeyStr *out) {
    out->v = sv_make("", 0);
    if (k->type == JSN_Identifier) {
        out->v = k->str;
    } else if (k->type == JSN_Literal) {
        if (k->lit == JS_LIT_STRING) {
            out->v = k->str2;
        } else if (k->lit == JS_LIT_NUMBER) {
            const int len = snprintf(out->buf, sizeof out->buf, "#%.17g", k->num);
            out->v = sv_make(out->buf, len > 0 ? (size_t)len : 0);
        }
    }
}

static bool IsKeyed(const JsNode *n) {
    return n->type == JSN_Property || n->type == JSN_MethodDefinition || n->type == JSN_PropertyDefinition ||
           n->type == JSN_TSPropertySignature;
}

// postprocess: a one-type union/intersection is its type.
static const JsNode *Unwrap(const JsNode *n) {
    while (n && (n->type == JSN_TSUnionType || n->type == JSN_TSIntersectionType) && jn_types(n).count == 1) {
        n = jn_types(n).items[0];
    }
    return n;
}

static bool IsChainOfNonNull(const JsNode *n) {
    return n->type == JSN_ChainExpression && jsf_Is(jn_expression(n), JSN_TSNonNullExpression);
}

static bool IsNonNullOfChain(const JsNode *n) {
    return n->type == JSN_TSNonNullExpression && jsf_Is(jn_expression(n), JSN_ChainExpression);
}

static bool IsJsxSpace(char ch) { return ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t'; }

static void JsxTokens(const JsNode *el, ConstNodes *nodes, Views *words) {
    const JsNodeList *children = &jn_children(el);
    for (uint32_t k = 0; k < children->count; k++) {
        const JsNode *c = children->items[k];
        if (c->type == JSN_JSXText) {
            const StrView raw = c->str;
            size_t i = 0;
            while (i < raw.len) {
                while (i < raw.len && IsJsxSpace(raw.ptr[i])) i++;
                size_t j = i;
                while (j < raw.len && !IsJsxSpace(raw.ptr[j])) j++;
                if (j > i) array_push(words, sv_make(raw.ptr + i, j - i));
                i = j;
            }
            continue;
        }
        if (c->type == JSN_JSXExpressionContainer && jsf_IsStringLiteral(jn_expression(c)) &&
            sv_eq_cstr(jn_expression(c)->str2, " ")) {
            continue;
        }
        array_push(nodes, c);
        array_push(words, SV_LIT("\x01"));
    }
}

static bool Same(Compare *cmp, const JsNode *a, const JsNode *b);

static bool Lists(Compare *cmp, const JsNodeList *a, const JsNodeList *b, bool skip_empty, const JsNode *owner) {
    ConstNodes la = ARRAY_INIT, lb = ARRAY_INIT;
    for (uint32_t i = 0; i < a->count; i++) {
        const JsNode *x = a->items[i];
        if (!(skip_empty && x && x->type == JSN_EmptyStatement)) array_push(&la, x);
    }
    for (uint32_t i = 0; i < b->count; i++) {
        const JsNode *x = b->items[i];
        if (!(skip_empty && x && x->type == JSN_EmptyStatement)) array_push(&lb, x);
    }
    bool ok = true;
    if (la.len != lb.len) {
        ok = Fail(cmp, owner, "list length");
    } else {
        for (size_t i = 0; i < la.len; i++) {
            if (!Same(cmp, la.items[i], lb.items[i])) {
                ok = false;
                break;
            }
        }
    }
    array_free(&la);
    array_free(&lb);
    return ok;
}

static void SortChars(Str *s) {
    for (size_t i = 1; i < s->len; i++) {
        const char c = s->ptr[i];
        size_t j = i;
        while (j > 0 && s->ptr[j - 1] > c) {
            s->ptr[j] = s->ptr[j - 1];
            j--;
        }
        s->ptr[j] = c;
    }
}

static bool SameJsx(Compare *cmp, const JsNode *a, const JsNode *b) {
    if (!Same(cmp, a->kid[0], b->kid[0]) || !Same(cmp, a->kid[1], b->kid[1])) return false;
    ConstNodes na = ARRAY_INIT, nb = ARRAY_INIT;
    Views wa = ARRAY_INIT, wb = ARRAY_INIT;
    JsxTokens(a, &na, &wa);
    JsxTokens(b, &nb, &wb);
    bool words_equal = wa.len == wb.len;
    for (size_t i = 0; words_equal && i < wa.len; i++) words_equal = sv_eq(wa.items[i], wb.items[i]);
    bool ok = true;
    if (!words_equal || na.len != nb.len) {
        ok = Fail(cmp, a, "JSX children");
    } else {
        for (size_t i = 0; i < na.len; i++) {
            if (!Same(cmp, na.items[i], nb.items[i])) {
                ok = false;
                break;
            }
        }
    }
    array_free(&na);
    array_free(&nb);
    array_free(&wa);
    array_free(&wb);
    return ok;
}

static bool Same(Compare *cmp, const JsNode *a, const JsNode *b) {
    a = Unwrap(a);
    b = Unwrap(b);
    if (!a || !b) return a == b ? true : Fail(cmp, a ? a : b, "missing node");
    if (++cmp->budget > 50000000) return Fail(cmp, a, "budget");
    // clean.js: ChainExpression(TSNonNull(x)) is TSNonNull(ChainExpression(x)).
    if ((IsChainOfNonNull(a) && IsNonNullOfChain(b)) || (IsNonNullOfChain(a) && IsChainOfNonNull(b))) {
        return Same(cmp, jn_expression(jn_expression(a)), jn_expression(jn_expression(b)));
    }
    if (a->type != b->type) return Fail(cmp, a, "type");
    switch ((JsNodeType)a->type) {
        case JSN_Literal:
            if (a->lit != b->lit) return Fail(cmp, a, "literal kind");
            switch ((JsLitKind)a->lit) {
                case JS_LIT_STRING:
                    return sv_eq(a->str2, b->str2) ? true : Fail(cmp, a, "string");
                case JS_LIT_NUMBER:
                    return (a->num == b->num || (a->num != a->num && b->num != b->num)) ? true : Fail(cmp, a, "number");
                case JS_LIT_BIGINT:
                    return sv_eq(a->str2, b->str2) ? true : Fail(cmp, a, "bigint");
                case JS_LIT_REGEXP: {
                    Str fa = str_from(a->str3), fb = str_from(b->str3);
                    SortChars(&fa);
                    SortChars(&fb);
                    const bool same = sv_eq(a->str2, b->str2) && sv_eq(str_view(&fa), str_view(&fb));
                    str_free(&fa);
                    str_free(&fb);
                    return same ? true : Fail(cmp, a, "regexp");
                }
                default:
                    return jn_has(a, JS_FLAG_BOOL_VALUE) == jn_has(b, JS_FLAG_BOOL_VALUE) ? true
                                                                                         : Fail(cmp, a, "literal");
            }
        case JSN_JSXText:
            return true;  // compared through JsxTokens
        case JSN_LogicalExpression: {
            ConstNodes oa = ARRAY_INIT, ob = ARRAY_INIT;
            LogicalOperands(a, a->op, &oa);
            LogicalOperands(b, a->op, &ob);
            bool ok = true;
            if (!sv_eq(a->op, b->op) || oa.len != ob.len) {
                ok = Fail(cmp, a, "logical chain");
            } else {
                for (size_t i = 0; i < oa.len; i++) {
                    if (!Same(cmp, oa.items[i], ob.items[i])) {
                        ok = false;
                        break;
                    }
                }
            }
            array_free(&oa);
            array_free(&ob);
            return ok;
        }
        default:
            break;
    }
    if (a->flags != b->flags) return Fail(cmp, a, "flags");
    if (!sv_eq(a->op, b->op) || !sv_eq(a->kind, b->kind)) return Fail(cmp, a, "operator/kind");
    if (a->tsflags != b->tsflags || !sv_eq(a->accessibility, b->accessibility)) return Fail(cmp, a, "modifiers");
    if (a->type == JSN_Identifier || a->type == JSN_PrivateIdentifier || a->type == JSN_JSXIdentifier ||
        a->type == JSN_TemplateElement) {
        if (!sv_eq(a->str, b->str)) return Fail(cmp, a, "name");
    }
    if (a->type == JSN_ExpressionStatement && jn_has(a, JS_FLAG_HAS_DIRECTIVE) && !sv_eq(a->str, b->str)) {
        return Fail(cmp, a, "directive");
    }
    if (a->type == JSN_JSXElement || a->type == JSN_JSXFragment) return SameJsx(cmp, a, b);
    for (int i = 0; i < 4; i++) {
        if (i == 0 && IsKeyed(a) && !jn_has(a, JS_FLAG_COMPUTED)) {
            if (!a->kid[0] || !b->kid[0]) return Fail(cmp, a, "key");
            KeyStr ka, kb;
            KeyString(a->kid[0], &ka);
            KeyString(b->kid[0], &kb);
            if (!sv_eq(ka.v, kb.v)) return Fail(cmp, a, "key");
            continue;
        }
        if (!Same(cmp, a->kid[i], b->kid[i])) return false;
    }
    const bool stmt_list = a->type == JSN_Program || a->type == JSN_BlockStatement || a->type == JSN_StaticBlock ||
                           a->type == JSN_SwitchCase || a->type == JSN_ClassBody;
    for (int i = 0; i < 2; i++) {
        if (!Lists(cmp, &a->list[i], &b->list[i], stmt_list && i == 0, a)) return false;
    }
    for (int i = 0; i < 4; i++) {
        if (!Same(cmp, a->ts[i], b->ts[i])) return false;
    }
    for (int i = 0; i < 2; i++) {
        if (!Lists(cmp, &a->tslist[i], &b->tslist[i], false, a)) return false;
    }
    return true;
}

// Pushes `prefix` + `v` onto `out`.
static void PushJoined(StrList *out, const char *prefix, StrView v) {
    Str s = str_from_cstr(prefix);
    str_append(&s, v);
    strlist_push(out, str_view(&s));
    str_free(&s);
}

// A comment as comparable pieces. A line comment splits at each `//`:
// Prettier can print two line comments as one (`a // x // y`, then a
// single comment on the next parse), and that keeps every word.
static void NormalizeComment(const JsComment *c, StrView text, StrList *out) {
    if (c->block) {
        Str s = str_from_cstr("B");
        for (size_t i = 0; i < c->value.len; i++) {
            const char ch = c->value.ptr[i];
            if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r') str_push(&s, ch);
        }
        strlist_push(out, str_view(&s));
        str_free(&s);
        return;
    }
    // (C++: text.substr(c.start, ...), in range: the comment came from parsing `text`.)
    StrView t = sv_sub(text, c->start, (size_t)(uint32_t)(c->end - c->start));
    if (!sv_eq_cstr(sv_sub(t, 0, 2), "//")) {  // #! <!-- -->
        while (t.len && (t.ptr[t.len - 1] == ' ' || t.ptr[t.len - 1] == '\t' || t.ptr[t.len - 1] == '\r')) t.len--;
        PushJoined(out, "L", t);
        return;
    }
    t = sv_tail(t, 2);
    while (true) {
        const size_t next = sv_find(t, SV_LIT("//"), 0);
        StrView piece = sv_sub(t, 0, next);
        while (piece.len && (piece.ptr[0] == ' ' || piece.ptr[0] == '\t')) {
            piece.ptr++;
            piece.len--;
        }
        while (piece.len && (piece.ptr[piece.len - 1] == ' ' || piece.ptr[piece.len - 1] == '\t' ||
                             piece.ptr[piece.len - 1] == '\r')) {
            piece.len--;
        }
        PushJoined(out, "L//", piece);
        if (next == SV_NPOS) break;
        t = sv_tail(t, next + 2);
    }
}

static bool StrListsEqual(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++) {
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    }
    return true;
}

// ---------------------------------------------------------------- public API

static bool EndsWithIgnoreCase(StrView path, const char *suffix) {
    const size_t n = strlen(suffix);
    if (path.len < n) return false;
    for (size_t i = 0; i < n; i++) {
        const char c = path.ptr[path.len - n + i];
        const char l = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        if (l != suffix[i]) return false;
    }
    return true;
}

void js_format_set_dialect_for_path(JsFormatOptions *opts, StrView path) {
    opts->typescript = false;
    opts->jsx = true;
    opts->dts = false;
    if (EndsWithIgnoreCase(path, ".tsx")) {
        opts->typescript = true;
    } else if (EndsWithIgnoreCase(path, ".ts") || EndsWithIgnoreCase(path, ".mts") ||
               EndsWithIgnoreCase(path, ".cts")) {
        opts->typescript = true;
        opts->jsx = false;
        opts->dts = EndsWithIgnoreCase(path, ".d.ts") || EndsWithIgnoreCase(path, ".d.mts") ||
                    EndsWithIgnoreCase(path, ".d.cts");
    }
}

// The comments and the printing (the C++ try block); the result's
// error/ok are set here. `text` is the normalised source, `parsed` its parse.
static void FormatParsed(JsFormatResult *r, StrView text, bool has_bom, JsParseResult *parsed,
                         const JsFormatOptions *opts) {
    JsfDocArena arena;
    jdoc_arena_init(&arena);
    const size_t nodes = CountNodes(parsed->program);
    arena.max_docs = 2000000 + nodes * 400;
    JsfPrinter printer;
    jsf_printer_init(&printer, text, opts, &arena);
    printer.print_limit = 1000000 + nodes * 60;

    // Comments: mergeNestledJsdocComments, then type-cast ends.
    Arena comment_store;
    arena_init(&comment_store);
    JsfComments comments = {NULL, 0, 0};
    for (size_t i = 0; i < parsed->comments.len; i++) {
        const JsComment *c = &parsed->comments.items[i];
        JsfComment *rec = (JsfComment *)arena_calloc(&comment_store, 1, sizeof(JsfComment));
        rec->block = c->block;
        rec->value = c->value;
        rec->start = c->start;
        rec->end = c->end;
        array_push(&comments, rec);
    }
    if (comments.len >= 2) {
        JsfComment *following = NULL;
        for (size_t i = comments.len; i-- > 0;) {
            JsfComment *c = comments.items[i];
            if (following && c->end == following->start && jsf_IsIndentableBlockComment(c) &&
                jsf_IsIndentableBlockComment(following)) {
                const size_t len = c->value.len + 4 + following->value.len;
                char *merged = (char *)arena_alloc(&comment_store, len + 1);
                if (c->value.len) memcpy(merged, c->value.ptr, c->value.len);
                memcpy(merged + c->value.len, "*//*", 4);
                if (following->value.len) memcpy(merged + c->value.len + 4, following->value.ptr, following->value.len);
                merged[len] = '\0';
                c->value = sv_make(merged, len);
                c->end = following->end;
                array_remove(&comments, i + 1);
            }
            following = c;
        }
    }
    Postprocess pp;
    pp.text = text;
    pp.printer = &printer;
    pp.type_cast_ends.items = NULL;
    pp.type_cast_ends.len = pp.type_cast_ends.cap = 0;
    for (size_t i = 0; i < comments.len; i++) {
        if (jsf_IsTypeCastComment(comments.items[i])) array_push(&pp.type_cast_ends, comments.items[i]->end);
    }
    JsNode *program = Visit(&pp, parsed->program);
    array_free(&pp.type_cast_ends);
    program->start = 0;
    program->end = (uint32_t)text.len;

    JsfFrame root;
    root.node = program;
    root.key = K_None;
    root.index = -1;
    root.list = NULL;
    array_push(&printer.stack, root);
    jsf_Attach(&printer, program, &comments);
    JsfDoc *doc = jsf_MainPrint(&printer, NULL);

    Str out = STR_INIT;
    JsParseResult before, after;
    bool parsed_verify = false;
    StrList ca = STRLIST_INIT, cb = STRLIST_INIT;
    Compare cmp;
    str_init(&cmp.why);
    cmp.budget = 0;

    // The C++ exceptions, in the order they would have been thrown (see
    // js_format_internal.h: pr->abort is the first of BudgetExceeded /
    // UnsupportedNode; a->exceeded is the doc budget running out).
    if (printer.abort == JSF_ABORT_UNSUPPORTED) {
        const JsNode *u = printer.unsupported;
        // (C++: NodeTypeName(u.node->type) dereferenced the node even when null.)
        str_appendf(&r->error, "unsupported syntax: %s", js_node_type_name(u ? u->type : JSN_None));
        r->error_line = u ? LineOf(text, u->start) : 0;
        goto done;
    }
    if (printer.abort == JSF_ABORT_BUDGET || arena.exceeded) {
        str_append_cstr(&r->error, "input too large or complex to format");
        goto done;
    }
    if (printer.bailout) {
        str_append_cstr(&r->error, "internal error (argument expansion)");
        goto done;
    }
    const JsfComment *lost = jsf_UnprintedComment(&printer);
    if (lost) {
        str_append_cstr(&r->error, "comment \"");
        str_append(&r->error, jsf_TrimJs(lost->value));
        str_append_cstr(&r->error, "\" was not printed");
        r->error_line = LineOf(text, lost->start);
        goto done;
    }
    JsfPrintOptions po;
    jdoc_print_options_init(&po);
    po.width = opts->width;
    po.tab_width = opts->indent;
    po.use_tabs = opts->use_tabs;
    uint64_t work = 0;
    po.work = &work;
    po.work_limit = 400000000ULL + (uint64_t)nodes * 20000ULL;
    if (!jdoc_print_doc_to_string(&arena, doc, &po, &out)) {
        str_append_cstr(&r->error, "input too large or complex to format");
        goto done;
    }

    if (opts->verify) {
        ParseLikePrettier(&before, text, opts, false);
        ParseLikePrettier(&after, str_view(&out), opts, false);
        parsed_verify = true;
        if (after.has_error || !after.program) {
            str_append_cstr(&r->error, "formatted output does not parse: ");
            if (after.errors.len == 0) {
                str_push(&r->error, '?');
            } else {
                js_error_full(&r->error, &after.errors.items[0]);
            }
            goto done;
        }
        if (!Same(&cmp, before.program, after.program)) {
            str_append(&r->error, str_view(&cmp.why));
            goto done;
        }
        for (size_t i = 0; i < before.comments.len; i++) NormalizeComment(&before.comments.items[i], text, &ca);
        for (size_t i = 0; i < after.comments.len; i++) NormalizeComment(&after.comments.items[i], str_view(&out), &cb);
        strlist_sort(&ca);
        strlist_sort(&cb);
        if (!StrListsEqual(&ca, &cb)) {
            str_append_cstr(&r->error, "comments differ after formatting");
            goto done;
        }
    }
    r->ok = true;
    str_clear(&r->text);
    if (has_bom) str_append(&r->text, SV_LIT("\xEF\xBB\xBF"));
    str_append(&r->text, str_view(&out));

done:
    strlist_free(&ca);
    strlist_free(&cb);
    str_free(&cmp.why);
    if (parsed_verify) {
        js_parse_result_free(&before);
        js_parse_result_free(&after);
    }
    str_free(&out);
    jsf_printer_free(&printer);
    array_free(&comments);
    arena_free(&comment_store);
    jdoc_arena_free(&arena);
}

void js_format(JsFormatResult *r, StrView src, const JsFormatOptions *opts) {
    JsFormatOptions defaults;
    if (!opts) {
        js_format_options_init(&defaults);
        opts = &defaults;
    }
    r->ok = false;
    r->text = str_from(src);
    str_init(&r->error);
    r->error_line = 0;

    Str text = STR_INIT;
    SanitizeUtf8(&text, src);
    bool has_bom = false;
    if (text.len >= 3 && memcmp(text.ptr, "\xEF\xBB\xBF", 3) == 0) {
        has_bom = true;
        str_erase(&text, 0, 3);
    }
    if (memchr(text.ptr ? text.ptr : "", '\r', text.len)) {
        Str t = STR_INIT;
        str_reserve(&t, text.len);
        for (size_t i = 0; i < text.len; i++) {
            if (text.ptr[i] == '\r') {
                str_push(&t, '\n');
                if (i + 1 < text.len && text.ptr[i + 1] == '\n') i++;
            } else {
                str_push(&t, text.ptr[i]);
            }
        }
        str_free(&text);
        text = t;
    }
    const StrView tv = str_view(&text);
    if (IsAllJsWhitespace(tv)) {
        r->ok = true;
        str_clear(&r->text);
        if (has_bom) str_append(&r->text, SV_LIT("\xEF\xBB\xBF"));
        str_free(&text);
        return;
    }

    JsParseResult parsed;
    ParseLikePrettier(&parsed, tv, opts, !opts->typescript);
    if (parsed.has_error || !parsed.program) {
        if (parsed.errors.len == 0) {
            str_append_cstr(&r->error, "parse error");
        } else {
            str_append(&r->error, str_view(&parsed.errors.items[0].message));
            r->error_line = (int)parsed.errors.items[0].loc.line;
        }
    } else if (TreeDepth(parsed.program, (size_t)opts->max_depth) > (size_t)opts->max_depth) {
        str_append_cstr(&r->error, "nesting too deep to format");
    } else {
        FormatParsed(r, tv, has_bom, &parsed, opts);
    }
    js_parse_result_free(&parsed);
    str_free(&text);
}
