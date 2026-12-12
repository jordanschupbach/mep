// Prettier 3.6.2's JSX printer: language-js/print/jsx.js.

#include <string.h>

#include "base/array.h"
#include "js_format_internal.h"

static bool IsJsxSpace(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

typedef ARRAY(StrView) Words;

// text.split(/([ \n\r\t]+)/): words at even indices, whitespace runs at odd
// (heap; array_free it).
static Words SplitJsx(StrView s) {
    Words out = ARRAY_INIT;
    size_t i = 0;
    size_t word_start = 0;
    while (i < s.len) {
        if (IsJsxSpace(s.ptr[i])) {
            array_push(&out, sv_sub(s, word_start, i - word_start));
            size_t j = i;
            while (j < s.len && IsJsxSpace(s.ptr[j])) j++;
            array_push(&out, sv_sub(s, i, j - i));
            i = j;
            word_start = j;
        } else {
            i++;
        }
    }
    array_push(&out, sv_tail(s, word_start));
    return out;
}

static StrView TrimJsx(StrView s) {
    size_t a = 0, b = s.len;
    while (a < b && IsJsxSpace(s.ptr[a])) a++;
    while (b > a && IsJsxSpace(s.ptr[b - 1])) b--;
    return sv_sub(s, a, b - a);
}

static bool HasNewlineChar(StrView s) { return sv_find_char(s, '\n', 0) != SV_NPOS; }

// `child.length === 1` with JS semantics: a string's UTF-16 length, an
// array doc's length; other docs have none.
static bool LengthIsOne(const JsfDoc *d) {
    if (!d) return false;
    if (d->kind == JSF_DOC_STRING) return jdoc_utf16_length(d->str) == 1;
    if (d->kind == JSF_DOC_ARRAY) return d->n == 1;
    return false;
}

static bool IsUnclosedElement(const JsNode *n) { return n->type == JSN_JSXElement && !jn_closing(n); }

static JsfDoc *SeparatorNoWhitespace(JsfDocArena *a, bool fbt, const JsfDoc *child, const JsNode *child_node,
                                     const JsNode *next) {
    if (fbt) return NULL;
    if (IsUnclosedElement(child_node) || (next && IsUnclosedElement(next))) {
        return LengthIsOne(child) ? a->softline : a->hardline;
    }
    return a->softline;
}

static JsfDoc *SeparatorWithWhitespace(JsfDocArena *a, bool fbt, const JsfDoc *child, const JsNode *child_node,
                                       const JsNode *next) {
    if (fbt) return a->hardline;
    if (LengthIsOne(child)) {
        return IsUnclosedElement(child_node) || (next && IsUnclosedElement(next)) ? a->hardline : a->softline;
    }
    return a->hardline;
}

typedef struct ChildParts {
    JsfPrinter *pr;
    JsfDoc *prev_part;
    JsfParts parts;
} ChildParts;

static void PushPart(ChildParts *st, JsfDoc *d) {
    st->prev_part = d;
    JsfDoc *last = st->parts.items[st->parts.len - 1];
    st->parts.items[st->parts.len - 1] = jdoc_cat(st->pr->a, 2, last, d);
}

static void PushLine(ChildParts *st, JsfDoc *d) {
    if (!d) return;
    st->prev_part = d;
    jdoc_push(st->pr->a, &st->parts, d);
    jdoc_push(st->pr->a, &st->parts, NULL);
}

// One child of PrintJsxChildren (the C++ Each lambda), on its frame.
static void PrintJsxChild(ChildParts *st, JsfDoc *jsx_whitespace, bool is_fbt) {
    JsfPrinter *pr = st->pr;
    JsfDocArena *a = pr->a;
    JsNode *n = jsf_node(pr);
    JsNode *next = jsf_Next(pr);
    if (n->type == JSN_JSXText) {
        const StrView text = jsf_Raw(n);
        if (jsf_IsMeaningfulJsxText(n)) {
            Words words = SplitJsx(text);
            size_t b = 0, e = words.len;
            if (words.items[0].len == 0) {
                b++;
                // (words[1]: an empty text would read past the end in the C++; never produced)
                if (b < words.len && HasNewlineChar(words.items[b])) {
                    JsfDoc *w1 = b + 1 < e ? jsf_Sv(pr, words.items[b + 1]) : NULL;
                    PushLine(st, SeparatorWithWhitespace(a, is_fbt, w1, n, next));
                } else {
                    PushLine(st, jsx_whitespace);
                }
                b++;
            }
            bool has_end_ws = false;
            StrView end_ws = {NULL, 0};
            if (e > b && words.items[e - 1].len == 0) {
                e--;
                if (e > b) {
                    end_ws = words.items[e - 1];
                    e--;
                    has_end_ws = true;
                }
            }
            if (e <= b) {
                array_free(&words);
                return;
            }
            for (size_t i = b; i < e; i++) {
                if ((i - b) % 2 == 1) {
                    PushLine(st, a->line);
                } else {
                    PushPart(st, jsf_Sv(pr, words.items[i]));
                }
            }
            if (has_end_ws) {
                if (HasNewlineChar(end_ws)) {
                    PushLine(st, SeparatorWithWhitespace(a, is_fbt, st->prev_part, n, next));
                } else {
                    PushLine(st, jsx_whitespace);
                }
            } else {
                PushLine(st, SeparatorNoWhitespace(a, is_fbt, st->prev_part, n, next));
            }
            array_free(&words);
        } else if (HasNewlineChar(text)) {
            size_t count = 0;
            for (size_t i = 0; i < text.len; i++) {
                if (text.ptr[i] == '\n') count++;
            }
            if (count > 1) PushLine(st, a->hardline);
        } else {
            PushLine(st, jsx_whitespace);
        }
    } else {
        PushPart(st, jsf_Print(pr));
        if (next && jsf_IsMeaningfulJsxText(next)) {
            const StrView trimmed = TrimJsx(jsf_Raw(next));
            Words words = SplitJsx(trimmed);
            JsfDoc *first = jsf_Sv(pr, words.items[0]);
            array_free(&words);
            PushLine(st, SeparatorNoWhitespace(a, is_fbt, first, n, next));
        } else {
            PushLine(st, a->hardline);
        }
    }
}

JsfParts jsf_PrintJsxChildren(JsfPrinter *pr, JsfDoc *jsx_whitespace, bool is_fbt) {
    ChildParts st;
    st.pr = pr;
    st.prev_part = NULL;
    st.parts.items = NULL;
    st.parts.len = st.parts.cap = 0;
    jdoc_push(pr->a, &st.parts, NULL);
    const JsNodeList *list = jsf_ListOf(jsf_node(pr), K_children);
    for (uint32_t i = 0; list && i < list->count; i++) {
        jsf_push_at(pr, K_children, (int)i);
        PrintJsxChild(&st, jsx_whitespace, is_fbt);
        jsf_pop(pr);
    }
    return st.parts;
}

static bool IsEmptyJsxElement(const JsNode *n) {
    const JsNodeList *ch = &jn_children(n);
    if (ch->count == 0) return true;
    if (ch->count > 1) return false;
    return ch->items[0]->type == JSN_JSXText && !jsf_IsMeaningfulJsxText(ch->items[0]);
}

// children.erase(begin + from, begin + to)
static void EraseParts(JsfParts *p, size_t from, size_t to) {
    memmove(p->items + from, p->items + to, (p->len - to) * sizeof *p->items);
    p->len -= to - from;
}

static size_t MinSize(size_t a, size_t b) { return a < b ? a : b; }

// The C++ at(i) past the end: a doc no other doc compares equal to.
static JsfDoc OutOfRange;

JsfDoc *jsf_PrintJsxElementInternal(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDocArena *a = pr->a;
    if (n->type == JSN_JSXElement && IsEmptyJsxElement(n)) {
        JsfDoc *open = jsf_PrintKey(pr, K_openingElement);
        return jdoc_cat(a, 2, open, jsf_PrintKey(pr, K_closingElement));
    }
    JsfDoc *opening = jsf_PrintKey(pr, K_openingElement);
    JsfDoc *closing = jsf_PrintKey(pr, K_closingElement);
    if (jn_children(n).count == 1 && jn_children(n).items[0]->type == JSN_JSXExpressionContainer &&
        (jn_expression(jn_children(n).items[0])->type == JSN_TemplateLiteral ||
         jn_expression(jn_children(n).items[0])->type == JSN_TaggedTemplateExpression)) {
        JsfParts printed = jsf_PrintAll(pr, K_children);
        return jdoc_cat(a, 3, opening, jdoc_cat_parts(a, &printed), closing);
    }

    // Replace `{" "}` with a JSXText " " (Prettier mutates node.children).
    {
        JsNodeList *ch = &n->list[0];
        bool any = false;
        for (uint32_t i = 0; i < ch->count; i++) {
            if (jsf_IsJsxWhitespaceExpression(pr, ch->items[i])) any = true;
        }
        if (any) {
            JsNodeList *items = jsf_synthetic_list(pr, ch->items, ch->count);
            for (uint32_t i = 0; i < items->count; i++) {
                JsNode *c = items->items[i];
                if (jsf_IsJsxWhitespaceExpression(pr, c)) {
                    JsNode *t = jsf_synthetic_node(pr);
                    t->type = JSN_JSXText;
                    t->str = SV_LIT(" ");
                    t->str2 = SV_LIT(" ");
                    t->start = c->start;
                    t->end = c->end;
                    items->items[i] = t;
                }
            }
            ch->items = items->items;
            ch->count = items->count;
        }
    }

    bool contains_tag = false, contains_text = false;
    int expressions = 0;
    for (uint32_t i = 0; i < jn_children(n).count; i++) {
        const JsNode *c = jn_children(n).items[i];
        if (jsf_IsJsxElement(c)) contains_tag = true;
        if (c->type == JSN_JSXExpressionContainer) expressions++;
        if (jsf_IsMeaningfulJsxText(c)) contains_text = true;
    }
    const bool multiple_attrs = n->type == JSN_JSXElement && jn_attributes(jn_opening(n)).count > 1;
    bool forced_break = jdoc_will_break(a, opening) || contains_tag || multiple_attrs || expressions > 1;

    JsfDoc *raw_ws = jsf_S(pr, pr->opts->single_quote ? "{' '}" : "{\" \"}");
    JsfDoc *jsx_ws = jdoc_if_break(a, jdoc_cat(a, 2, raw_ws, a->softline), jsf_S(pr, " "), 0);
    const bool is_fbt = n->type == JSN_JSXElement && jsf_Is(jn_name(jn_opening(n)), JSN_JSXIdentifier) &&
                        sv_eq_cstr(jn_name(jn_opening(n))->str, "fbt");

    JsfParts children = jsf_PrintJsxChildren(pr, jsx_ws, is_fbt);

    JsfDoc *const hl = a->hardline;
    JsfDoc *const sl = a->softline;
    for (size_t idx = children.len >= 2 ? children.len - 1 : 0; idx-- > 0;) {
        const size_t i = idx;
        JsfDoc *c0 = i < children.len ? children.items[i] : &OutOfRange;
        JsfDoc *c1 = i + 1 < children.len ? children.items[i + 1] : &OutOfRange;
        JsfDoc *c2 = i + 2 < children.len ? children.items[i + 2] : &OutOfRange;
        const bool pair_empty = !c0 && !c1;
        const bool pair_hardlines = c0 == hl && !c1 && c2 == hl;
        const bool line_then_ws = (c0 == sl || c0 == hl) && !c1 && c2 == jsx_ws;
        const bool ws_then_line = c0 == jsx_ws && !c1 && (c2 == sl || c2 == hl);
        const bool double_ws = c0 == jsx_ws && !c1 && c2 == jsx_ws;
        const bool hard_soft = (c0 == sl && !c1 && c2 == hl) || (c0 == hl && !c1 && c2 == sl);
        if ((pair_hardlines && contains_text) || pair_empty || line_then_ws || double_ws || hard_soft) {
            EraseParts(&children, i, MinSize(i + 2, children.len));
        } else if (ws_then_line) {
            EraseParts(&children, i + 1, MinSize(i + 3, children.len));
        }
        if (idx > children.len) idx = children.len;
    }

    // empty_or_line
#define EMPTY_OR_LINE(d) ((d) == NULL || (d) == a->line || (d) == hl || (d) == sl)
    while (children.len != 0 && EMPTY_OR_LINE(children.items[children.len - 1])) children.len--;
    while (children.len > 1 && EMPTY_OR_LINE(children.items[0]) && EMPTY_OR_LINE(children.items[1])) {
        EraseParts(&children, 0, 2);
    }
#undef EMPTY_OR_LINE

    JsfParts multiline = {NULL, 0, 0};
    jdoc_push(a, &multiline, NULL);
    for (size_t i = 0; i < children.len; i++) {
        JsfDoc *child = children.items[i];
        JsfDoc **last = NULL;
        if (child == jsx_ws) {
            if (i == 1 && jdoc_is_empty_doc(a, children.items[0])) {
                if (children.len == 2) {
                    last = &multiline.items[multiline.len - 1];
                    *last = jdoc_cat(a, 2, *last, raw_ws);
                    continue;
                }
                jdoc_push(a, &multiline, jdoc_cat(a, 2, raw_ws, hl));
                jdoc_push(a, &multiline, NULL);
                continue;
            } else if (i == children.len - 1) {
                last = &multiline.items[multiline.len - 1];
                *last = jdoc_cat(a, 2, *last, raw_ws);
                continue;
            } else if (i >= 2 && children.items[i - 1] == NULL && children.items[i - 2] == hl) {
                last = &multiline.items[multiline.len - 1];
                *last = jdoc_cat(a, 2, *last, raw_ws);
                continue;
            }
        }
        if (i % 2 == 0) {
            JsfDoc *prev = multiline.items[multiline.len - 1];
            multiline.items[multiline.len - 1] = jdoc_cat(a, 2, prev, child);
        } else {
            jdoc_push(a, &multiline, child);
            jdoc_push(a, &multiline, NULL);
        }
        if (jdoc_will_break(a, child)) forced_break = true;
    }

    JsfDoc *content = contains_text ? jdoc_fill(a, &multiline) : jdoc_group(a, jdoc_cat_parts(a, &multiline), true, 0);
    JsfDoc *multi_line_elem =
        jdoc_group(a, jdoc_cat(a, 4, opening, jdoc_indent(a, jdoc_cat(a, 2, hl, content)), hl, closing), false, 0);
    if (forced_break) return multi_line_elem;
    JsfParts flat = {NULL, 0, 0};
    jdoc_push(a, &flat, opening);
    jdoc_push_all(a, &flat, &children);
    jdoc_push(a, &flat, closing);
    JsfParts states = {NULL, 0, 0};
    jdoc_push(a, &states, jdoc_group(a, jdoc_cat_parts(a, &flat), false, 0));
    jdoc_push(a, &states, multi_line_elem);
    return jdoc_conditional_group(a, &states, false);
}

static bool PathIsArrow(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_ArrowFunctionExpression;
}
static bool PathIsCall(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return jsf_IsCallExpression(x);
}
static bool PathIsJsxExpressionContainer(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_JSXExpressionContainer;
}
static bool PathIsChain(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_ChainExpression;
}

static bool ShouldBreakJsxElement(const JsfPrinter *pr) {
    const JsfPathPredFn m1[3] = {{NULL, NULL}, {PathIsArrow, NULL}, {PathIsCall, NULL}};
    const JsfPathPredFn m2[4] = {{NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {PathIsJsxExpressionContainer, NULL}};
    const JsfPathPredFn m3[5] = {
        {NULL, NULL}, {NULL, NULL}, {NULL, NULL}, {PathIsChain, NULL}, {PathIsJsxExpressionContainer, NULL}};
    return jsf_Match(pr, m1, 3) && (jsf_Match(pr, m2, 4) || jsf_Match(pr, m3, 5));
}

JsfDoc *jsf_MaybeWrapJsxElementInParens(JsfPrinter *pr, JsfDoc *elem) {
    JsNode *p = jsf_parent(pr);
    switch (p->type) {
        case JSN_ArrayExpression:
        case JSN_JSXAttribute:
        case JSN_JSXElement:
        case JSN_JSXExpressionContainer:
        case JSN_JSXFragment:
        case JSN_ExpressionStatement:
        case JSN_CallExpression:
        case JSN_ConditionalExpression:
            return elem;
        default:
            break;
    }
    const bool should_break = ShouldBreakJsxElement(pr);
    const bool needs_parens = jsf_NeedsParens(pr);
    JsfDocArena *a = pr->a;
    JsfDoc *open = needs_parens ? NULL : jdoc_if_break(a, jsf_S(pr, "("), NULL, 0);
    JsfDoc *body = jdoc_indent(a, jdoc_cat(a, 2, a->softline, elem));
    JsfDoc *close = needs_parens ? NULL : jdoc_if_break(a, jsf_S(pr, ")"), NULL, 0);
    return jdoc_group(a, jdoc_cat(a, 4, open, body, a->softline, close), should_break, 0);
}

JsfDoc *jsf_PrintJsxElement(JsfPrinter *pr) {
    JsfDoc *elem = jsf_PrintJsxElementInternal(pr);
    return jsf_MaybeWrapJsxElementInParens(pr, jsf_PrintComments(pr, elem));
}

JsfDoc *jsf_PrintJsxAttribute(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(pr->a, &parts, jsf_PrintKey(pr, K_name));
    if (jn_value(n)) {
        JsfDoc *res;
        if (jsf_IsStringLiteral(jn_value(n))) {
            const StrView raw = jsf_Raw(jn_value(n));
            // raw.substr(1, raw.size() - 2): a string literal's raw is at least its two quotes
            Str final_s = str_from(sv_sub(raw, 1, raw.len - 2));
            str_replace_all(&final_s, SV_LIT("&apos;"), SV_LIT("'"));
            str_replace_all(&final_s, SV_LIT("&quot;"), SV_LIT("\""));
            size_t dq = 0, sq = 0;
            for (size_t i = 0; i < final_s.len; i++) {
                if (final_s.ptr[i] == '"') dq++;
                if (final_s.ptr[i] == '\'') sq++;
            }
            const bool prefer_single = pr->opts->jsx_single_quote;
            const size_t pc = prefer_single ? sq : dq;
            const size_t ac = prefer_single ? dq : sq;
            const char quote = pc > ac ? (prefer_single ? '"' : '\'') : (prefer_single ? '\'' : '"');
            if (quote == '"') {
                str_replace_all(&final_s, SV_LIT("\""), SV_LIT("&quot;"));
            } else {
                str_replace_all(&final_s, SV_LIT("'"), SV_LIT("&apos;"));
            }
            const StrView q = quote == '"' ? SV_LIT("\"") : SV_LIT("'");
            JsfDoc *own = jdoc_own(pr->a, jsf_cat(pr, 3, q, str_view(&final_s), q));
            str_free(&final_s);
            jsf_push(pr, K_value);
            res = jsf_PrintComments(pr, jdoc_replace_end_of_line(pr->a, own->str));
            jsf_pop(pr);
        } else {
            res = jsf_PrintKey(pr, K_value);
        }
        jdoc_push(pr->a, &parts, jsf_S(pr, "="));
        jdoc_push(pr->a, &parts, res);
    }
    return jdoc_cat_parts(pr->a, &parts);
}

static bool ShouldInlineJsxExpression(JsfPrinter *pr, const JsNode *x, const JsNode *par) {
    if (x->type == JSN_JSXEmptyExpression) return true;
    if (jsf_HasComment(pr, x, 0, NULL, NULL)) return false;
    return jsf_IsArrayExpression(x) || jsf_IsObjectExpression(x) || x->type == JSN_ArrowFunctionExpression ||
           (x->type == JSN_AwaitExpression &&
            (ShouldInlineJsxExpression(pr, jn_argument(x), x) || jn_argument(x)->type == JSN_JSXElement)) ||
           jsf_IsCallExpression(x) || x->type == JSN_FunctionExpression || x->type == JSN_TemplateLiteral ||
           x->type == JSN_TaggedTemplateExpression ||
           (jsf_IsJsxElement(par) && (x->type == JSN_ConditionalExpression || jsf_IsBinaryish(x)));
}

JsfDoc *jsf_PrintJsxExpressionContainer(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDocArena *a = pr->a;
    if (ShouldInlineJsxExpression(pr, jn_expression(n), jsf_parent(pr))) {
        JsfDoc *open = jsf_S(pr, "{");
        JsfDoc *e = jsf_PrintKey(pr, K_expression);
        return jdoc_group(a, jdoc_cat(a, 4, open, e, a->line_suffix_boundary, jsf_S(pr, "}")), false, 0);
    }
    JsfDoc *open = jsf_S(pr, "{");
    JsfDoc *e = jsf_PrintKey(pr, K_expression);
    return jdoc_group(
        a, jdoc_cat(a, 5, open, jdoc_indent(a, jdoc_cat(a, 2, a->softline, e)), a->softline, a->line_suffix_boundary,
                    jsf_S(pr, "}")),
        false, 0);
}

JsfDoc *jsf_PrintJsxOpeningElement(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDocArena *a = pr->a;
    const bool name_has_comments =
        jsf_HasComment(pr, jn_name(n), 0, NULL, NULL) || jsf_HasComment(pr, jn_typeArguments(n), 0, NULL, NULL);
    const JsNodeList *attrs = &jn_attributes(n);
    if (jn_has(n, JS_FLAG_SELF_CLOSING) && attrs->count == 0 && !name_has_comments) {
        JsfDoc *lt = jsf_S(pr, "<");
        JsfDoc *name = jsf_PrintKey(pr, K_name);
        JsfDoc *targs = jsf_PrintKey(pr, K_typeArguments);
        return jdoc_cat(a, 4, lt, name, targs, jsf_S(pr, " />"));
    }
    if (attrs->count == 1 && attrs->items[0]->type == JSN_JSXAttribute &&
        jsf_IsStringLiteral(jn_value(attrs->items[0])) &&
        sv_find_char(jn_value(attrs->items[0])->str2, '\n', 0) == SV_NPOS && !name_has_comments &&
        !jsf_HasComment(pr, attrs->items[0], 0, NULL, NULL)) {
        JsfParts ps = {NULL, 0, 0};
        jdoc_push(a, &ps, jsf_S(pr, "<"));
        jdoc_push(a, &ps, jsf_PrintKey(pr, K_name));
        jdoc_push(a, &ps, jsf_PrintKey(pr, K_typeArguments));
        jdoc_push(a, &ps, jsf_S(pr, " "));
        JsfParts printed = jsf_PrintAll(pr, K_attributes);
        jdoc_push_all(a, &ps, &printed);
        jdoc_push(a, &ps, jsf_S(pr, jn_has(n, JS_FLAG_SELF_CLOSING) ? " />" : ">"));
        return jdoc_group(a, jdoc_cat_parts(a, &ps), false, 0);
    }
    bool should_break = false;
    for (uint32_t i = 0; i < attrs->count; i++) {
        const JsNode *at = attrs->items[i];
        if (at->type == JSN_JSXAttribute && jsf_IsStringLiteral(jn_value(at)) &&
            sv_find_char(jn_value(at)->str2, '\n', 0) != SV_NPOS) {
            should_break = true;
        }
    }
    JsfParts attr_parts = {NULL, 0, 0};
    const JsNodeList *list = jsf_ListOf(n, K_attributes);
    for (uint32_t i = 0; list && i < list->count; i++) {
        jsf_push_at(pr, K_attributes, (int)i);
        jdoc_push(a, &attr_parts, jdoc_cat(a, 2, a->line, jsf_Print(pr)));
        jsf_pop(pr);
    }
    JsfParts ps = {NULL, 0, 0};
    jdoc_push(a, &ps, jsf_S(pr, "<"));
    jdoc_push(a, &ps, jsf_PrintKey(pr, K_name));
    jdoc_push(a, &ps, jsf_PrintKey(pr, K_typeArguments));
    jdoc_push(a, &ps, jdoc_indent(a, jdoc_cat_parts(a, &attr_parts)));
    if (jn_has(n, JS_FLAG_SELF_CLOSING)) {
        jdoc_push(a, &ps, a->line);
        jdoc_push(a, &ps, jsf_S(pr, "/>"));
    } else {
        const bool last_attr_trailing =
            attrs->count != 0 && jsf_HasComment(pr, attrs->items[attrs->count - 1], JSF_C_TRAILING, NULL, NULL);
        const bool same_line = (attrs->count == 0 && !name_has_comments) ||
                               (pr->opts->bracket_same_line && (!name_has_comments || attrs->count != 0) &&
                                !last_attr_trailing);
        if (same_line) {
            jdoc_push(a, &ps, jsf_S(pr, ">"));
        } else {
            jdoc_push(a, &ps, a->softline);
            jdoc_push(a, &ps, jsf_S(pr, ">"));
        }
    }
    return jdoc_group(a, jdoc_cat_parts(a, &ps), should_break, 0);
}

JsfDoc *jsf_PrintJsxClosingElement(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDocArena *a = pr->a;
    JsfParts parts = {NULL, 0, 0};
    jdoc_push(a, &parts, jsf_S(pr, "</"));
    JsfDoc *printed = jsf_PrintKey(pr, K_name);
    if (jsf_HasComment(pr, jn_name(n), JSF_C_LEADING | JSF_C_LINE, NULL, NULL)) {
        jdoc_push(a, &parts, jdoc_indent(a, jdoc_cat(a, 2, a->hardline, printed)));
        jdoc_push(a, &parts, a->hardline);
    } else if (jsf_HasComment(pr, jn_name(n), JSF_C_LEADING | JSF_C_BLOCK, NULL, NULL)) {
        jdoc_push(a, &parts, jsf_S(pr, " "));
        jdoc_push(a, &parts, printed);
    } else {
        jdoc_push(a, &parts, printed);
    }
    jdoc_push(a, &parts, jsf_S(pr, ">"));
    return jdoc_cat_parts(a, &parts);
}

JsfDoc *jsf_PrintJsxOpeningClosingFragment(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDocArena *a = pr->a;
    const bool has_comment = jsf_HasComment(pr, n, 0, NULL, NULL);
    const bool has_own_line = jsf_HasComment(pr, n, JSF_C_LINE, NULL, NULL);
    const bool opening = n->type == JSN_JSXOpeningFragment;
    JsfDoc *lt = jsf_S(pr, opening ? "<" : "</");
    JsfDoc *before = has_own_line ? a->hardline : (has_comment && !opening ? jsf_S(pr, " ") : NULL);
    JsfDoc *dangling = jsf_PrintDanglingComments(pr, false, NULL, NULL, K_None);
    return jdoc_cat(a, 4, lt, jdoc_indent(a, jdoc_cat(a, 2, before, dangling)), has_own_line ? a->hardline : NULL,
                    jsf_S(pr, ">"));
}

JsfDoc *jsf_PrintJsxEmptyExpression(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const bool requires_hardline = jsf_HasComment(pr, n, JSF_C_LINE, NULL, NULL);
    JsfDoc *dangling = jsf_PrintDanglingComments(pr, requires_hardline, NULL, NULL, K_None);
    return jdoc_cat(pr->a, 2, dangling, requires_hardline ? pr->a->hardline : NULL);
}

JsfDoc *jsf_PrintJsxSpreadAttribute(JsfPrinter *pr) {
    JsfDocArena *a = pr->a;
    jsf_push(pr, jsf_node(pr)->type == JSN_JSXSpreadAttribute ? K_argument : K_expression);
    JsNode *arg = jsf_node(pr);
    JsfDoc *dots = jsf_S(pr, "...");
    JsfDoc *printed = jdoc_cat(a, 2, dots, jsf_MainPrint(pr, NULL));
    JsfDoc *inner;
    if (!jsf_HasComment(pr, arg, 0, NULL, NULL) || !jsf_WillPrintOwnComments(pr)) {
        inner = printed;
    } else {
        inner = jdoc_cat(a, 2, jdoc_indent(a, jdoc_cat(a, 2, a->softline, jsf_PrintComments(pr, printed))),
                         a->softline);
    }
    jsf_pop(pr);
    JsfDoc *open = jsf_S(pr, "{");
    return jdoc_cat(a, 3, open, inner, jsf_S(pr, "}"));
}

JsfDoc *jsf_PrintJsx(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    switch (n->type) {
        case JSN_JSXAttribute:
            return jsf_PrintJsxAttribute(pr);
        case JSN_JSXIdentifier:
            return jsf_Sv(pr, n->str);
        case JSN_JSXNamespacedName: {
            JsfDoc *ns = jsf_PrintKey(pr, K_nspace);
            JsfDoc *colon = jsf_S(pr, ":");
            JsfDoc *name = jsf_PrintKey(pr, K_name);
            return jdoc_cat(pr->a, 3, ns, colon, name);
        }
        case JSN_JSXMemberExpression: {
            JsfDoc *obj = jsf_PrintKey(pr, K_object);
            JsfDoc *dot = jsf_S(pr, ".");
            JsfDoc *prop = jsf_PrintKey(pr, K_property);
            return jdoc_cat(pr->a, 3, obj, dot, prop);
        }
        case JSN_JSXSpreadAttribute:
        case JSN_JSXSpreadChild:
            return jsf_PrintJsxSpreadAttribute(pr);
        case JSN_JSXExpressionContainer:
            return jsf_PrintJsxExpressionContainer(pr);
        case JSN_JSXFragment:
        case JSN_JSXElement:
            return jsf_PrintJsxElement(pr);
        case JSN_JSXOpeningElement:
            return jsf_PrintJsxOpeningElement(pr);
        case JSN_JSXClosingElement:
            return jsf_PrintJsxClosingElement(pr);
        case JSN_JSXOpeningFragment:
        case JSN_JSXClosingFragment:
            return jsf_PrintJsxOpeningClosingFragment(pr);
        case JSN_JSXEmptyExpression:
            return jsf_PrintJsxEmptyExpression(pr);
        default:
            // UnsupportedNode (a doc allocation past the budget threw BudgetExceeded first in the C++)
            if (!pr->abort) {
                if (pr->a->exceeded) {
                    pr->abort = JSF_ABORT_BUDGET;
                } else {
                    pr->abort = JSF_ABORT_UNSUPPORTED;
                    pr->unsupported = n;
                }
            }
            return NULL;
    }
}
