// Prettier 3.6.2's expression printers: language-js/print/{member,
// member-chain,call-expression,call-arguments,assignment,binaryish,
// ternary-old,arrow-function,function-parameters,object,array,
// template-literal}.js.
//
// Evaluation order: C leaves the order of function arguments and of the
// items of an initializer list unspecified, while the C++ braced lists
// (Cat({...}), Parts{...}) ran left to right. Every call with an effect on
// the printer (jsf_Print*, comments marked printed, group ids) is therefore
// made in its own statement, in the C++ order, before the docs are put
// together; CAT() only ever sees docs already made and pure builders.
//
// ArgExpansionBailout (pr->bailout): set by jsf_PrintFunctionParameters and
// jsf_PrintArrowFunctionSignature; the frames here between those and the
// two catches in jsf_PrintCallArguments return at once when it is set.

#include <stdlib.h>
#include <string.h>

#include "js_format_internal.h"

static JsfDoc *cat_n(JsfPrinter *pr, JsfDoc **items, size_t n) {
    JsfParts p = {items, n, n};
    return jdoc_cat_parts(pr->a, &p);
}
// Cat({...}) over docs already made.
#define CAT(...) cat_n(pr, (JsfDoc *[]){__VA_ARGS__}, sizeof((JsfDoc *[]){__VA_ARGS__}) / sizeof(JsfDoc *))
#define S(lit) jsf_S(pr, lit)
#define SV(v) jsf_Sv(pr, v)
#define LINE (pr->a->line)
#define SOFTLINE (pr->a->softline)
#define HARDLINE (pr->a->hardline)
#define GROUP(d) jdoc_group(pr->a, (d), false, 0)
#define GROUPB(d, b) jdoc_group(pr->a, (d), (b), 0)
#define INDENT(d) jdoc_indent(pr->a, (d))
#define IFBREAK(b, f) jdoc_if_break(pr->a, (b), (f), 0)
#define WILL_BREAK(d) jdoc_will_break(pr->a, (d))
#define PUSH(p, d) jdoc_push(pr->a, &(p), (d))

static JsfDoc *cat_parts(JsfPrinter *pr, const JsfParts *p) { return jdoc_cat_parts(pr->a, p); }

// A ConditionalGroup over `n` states.
static JsfDoc *cond_group_n(JsfPrinter *pr, JsfDoc **items, size_t n) {
    JsfParts p = {items, n, n};
    return jdoc_conditional_group(pr->a, &p, false);
}
#define COND_GROUP(...) \
    cond_group_n(pr, (JsfDoc *[]){__VA_ARGS__}, sizeof((JsfDoc *[]){__VA_ARGS__}) / sizeof(JsfDoc *))

// ---------------------------------------------------------------- member.js

JsfDoc *jsf_PrintMemberLookup(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *property = jsf_PrintKey(pr, K_property);
    JsfDoc *optional = jsf_PrintOptionalToken(pr);
    if (!jn_has(n, JS_FLAG_COMPUTED)) return CAT(optional, S("."), property);
    if (!jn_property(n) || jsf_IsNumericLiteral(jn_property(n))) return CAT(optional, S("["), property, S("]"));
    return GROUP(CAT(optional, S("["), INDENT(CAT(SOFTLINE, property)), SOFTLINE, S("]")));
}

static bool IsCallExpressionWithArguments(JsfPrinter *pr, const JsNode *n) {
    if (jsf_Is(n, JSN_ChainExpression) || jsf_Is(n, JSN_TSNonNullExpression)) n = jn_expression(n);
    if (!jsf_IsCallExpression(n)) return false;
    JsfNodes args = jsf_GetCallArguments(pr, n);
    return args.len != 0;
}

static bool pred_first_non_member(const JsNode *x, void *ctx) {
    (void)ctx;
    return !(jsf_IsMemberExpression(x) || x->type == JSN_TSNonNullExpression);
}
static bool pred_first_non_chain(const JsNode *x, void *ctx) {
    (void)ctx;
    return x->type != JSN_ChainExpression && x->type != JSN_TSNonNullExpression;
}

JsfDoc *jsf_PrintMemberExpression(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *object_doc = jsf_PrintKey(pr, K_object);
    JsfDoc *lookup = jsf_PrintMemberLookup(pr);
    JsNode *first_non_member = jsf_FindAncestor(pr, pred_first_non_member, NULL);
    JsNode *first_non_chain = jsf_FindAncestor(pr, pred_first_non_chain, NULL);
    const bool should_inline =
        (first_non_member && (first_non_member->type == JSN_NewExpression ||
                              (first_non_member->type == JSN_AssignmentExpression &&
                               jn_left(first_non_member)->type != JSN_Identifier))) ||
        jn_has(n, JS_FLAG_COMPUTED) ||
        (jn_object(n)->type == JSN_Identifier && jn_property(n)->type == JSN_Identifier &&
         !jsf_IsMemberExpression(first_non_chain)) ||
        ((jsf_Is(first_non_chain, JSN_AssignmentExpression) || jsf_Is(first_non_chain, JSN_VariableDeclarator)) &&
         (IsCallExpressionWithArguments(pr, jn_object(n)) || jsf_HasLabel(object_doc, JSF_LABEL_MEMBER_CHAIN)));
    const uint32_t lbl = object_doc && object_doc->kind == JSF_DOC_LABEL ? object_doc->label : 0;
    return jdoc_label(pr->a, lbl, CAT(object_doc, should_inline ? lookup : GROUP(INDENT(CAT(SOFTLINE, lookup)))));
}

// ---------------------------------------------------------------- call-expression.js

bool jsf_IsCommonsJsOrAmdModuleDefinition(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (n->type != JSN_CallExpression || jn_has(n, JS_FLAG_OPTIONAL)) return false;
    if (!jsf_Is(jn_callee(n), JSN_Identifier)) return false;
    const JsfNodes args = jsf_GetCallArguments(pr, n);
    if (sv_eq_cstr(jn_callee(n)->str, "require")) {
        return (args.len == 1 && jsf_IsStringLiteral(args.items[0])) || args.len > 1;
    }
    if (sv_eq_cstr(jn_callee(n)->str, "define") && jsf_parent(pr)->type == JSN_ExpressionStatement) {
        return args.len == 1 || (args.len == 2 && args.items[0]->type == JSN_ArrayExpression) ||
               (args.len == 3 && jsf_IsStringLiteral(args.items[0]) && args.items[1]->type == JSN_ArrayExpression);
    }
    return false;
}

JsfDoc *jsf_PrintCallee(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (n->type == JSN_ImportExpression) return S("import");
    return jsf_PrintKey(pr, K_callee);
}

static void collect_main_print(JsfPrinter *pr, int i, void *ctx) {
    (void)i;
    JsfParts *printed = ctx;
    JsfDoc *d = jsf_MainPrint(pr, NULL);
    PUSH(*printed, d);
}

JsfDoc *jsf_PrintCallExpression(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const bool is_new = n->type == JSN_NewExpression;
    const bool is_import = n->type == JSN_ImportExpression;
    JsfDoc *optional = jsf_PrintOptionalToken(pr);
    const JsfNodes args = jsf_GetCallArguments(pr, n);
    const bool template_single = args.len == 1 && jsf_IsTemplateOnItsOwnLine(pr, args.items[0]);
    if (template_single || jsf_IsCommonsJsOrAmdModuleDefinition(pr) || jsf_IsTestCall(pr, n, jsf_parent(pr))) {
        JsfParts printed = {0};
        jsf_IterateCallArgumentsPath(pr, collect_main_print, &printed);
        JsfDoc *callee = jsf_PrintCallee(pr);
        JsfDoc *type_params = jsf_PrintFunctionTypeParameters(pr);
        return CAT(is_new ? S("new ") : NULL, callee, optional, type_params, S("("),
                   jdoc_join(pr->a, S(", "), &printed), S(")"));
    }
    if (!is_import && !is_new && jsf_IsMemberish(jn_callee(n))) {
        jsf_push(pr, K_callee);
        bool callee_parens;
        if (jsf_node(pr)->type == JSN_ChainExpression) {
            jsf_push(pr, K_expression);
            callee_parens = jsf_NeedsParens(pr);
            jsf_pop(pr);
        } else {
            callee_parens = jsf_NeedsParens(pr);
        }
        jsf_pop(pr);
        if (!callee_parens) return jsf_PrintMemberChain(pr);
    }
    JsfDoc *callee = jsf_PrintCallee(pr);
    JsfDoc *type_params = jsf_PrintFunctionTypeParameters(pr);
    JsfDoc *call_args = jsf_PrintCallArguments(pr);
    JsfDoc *contents = CAT(is_new ? S("new ") : NULL, callee, optional, type_params, call_args);
    if (is_import || jsf_IsCallExpression(jn_callee(n))) return GROUP(contents);
    return contents;
}

// ---------------------------------------------------------------- member-chain.js

typedef struct PrintedNode {
    JsNode *node;
    JsfDoc *printed;
    bool needs_parens;
    bool has_trailing_empty_line;
} PrintedNode;

// std::vector<PrintedNode>, grown in the doc arena.
typedef struct PrintedNodes {
    PrintedNode *items;
    size_t len, cap;
} PrintedNodes;

static void pn_push(JsfPrinter *pr, PrintedNodes *v, PrintedNode x) {
    if (v->len == v->cap) {
        const size_t cap = v->cap ? v->cap * 2 : 8;
        PrintedNode *items = arena_alloc(&pr->a->mem, cap * sizeof *items);
        if (v->len) memcpy(items, v->items, v->len * sizeof *items);
        v->items = items;
        v->cap = cap;
    }
    v->items[v->len++] = x;
}

static PrintedNode pn_make(JsNode *n, JsfDoc *printed, bool needs_parens, bool has_trailing_empty_line) {
    PrintedNode p = {n, printed, needs_parens, has_trailing_empty_line};
    return p;
}

static bool IsFactory(StrView name) {
    if (name.len == 0) return false;
    if (name.ptr[0] >= 'A' && name.ptr[0] <= 'Z') return true;
    for (size_t i = 0; i < name.len; i++) {
        if (name.ptr[i] != '$' && name.ptr[i] != '_') return false;
    }
    return true;
}

static bool should_insert_empty_line_after(JsfPrinter *pr, const JsNode *n) {
    const int64_t next_idx = jsf_GetNextNonSpaceNonCommentCharacterIndex(pr, n->end);
    if (jsf_CharAt(pr, next_idx) == ')') return next_idx != JSF_NO_INDEX && jsf_IsNextLineEmptyAfterIndex(pr, next_idx + 1);
    return jsf_IsNextLineEmpty(pr, n);
}

static void member_chain_rec(JsfPrinter *pr, PrintedNodes *printed_nodes) {
    JsNode *n = jsf_node(pr);
    if (n->type == JSN_ChainExpression) {
        jsf_push(pr, K_expression);
        member_chain_rec(pr, printed_nodes);
        jsf_pop(pr);
        return;
    }
    if (jsf_IsCallExpression(n) && (jsf_IsMemberish(jn_callee(n)) || jsf_IsCallExpression(jn_callee(n)))) {
        const bool trailing_empty = should_insert_empty_line_after(pr, n);
        JsfDoc *optional = jsf_PrintOptionalToken(pr);
        JsfDoc *type_params = jsf_PrintFunctionTypeParameters(pr);
        JsfDoc *call_args = jsf_PrintCallArguments(pr);
        JsfDoc *d = jsf_PrintComments(pr, CAT(optional, type_params, call_args));
        pn_push(pr, printed_nodes, pn_make(n, CAT(d, trailing_empty ? HARDLINE : NULL), false, trailing_empty));
        jsf_push(pr, K_callee);
        member_chain_rec(pr, printed_nodes);
        jsf_pop(pr);
    } else if (jsf_IsMemberish(n)) {
        const bool np = jsf_NeedsParens(pr);
        JsfDoc *lookup = jsf_PrintMemberLookup(pr);
        pn_push(pr, printed_nodes, pn_make(n, jsf_PrintComments(pr, lookup), np, false));
        jsf_push(pr, K_object);
        member_chain_rec(pr, printed_nodes);
        jsf_pop(pr);
    } else if (n->type == JSN_TSNonNullExpression) {
        pn_push(pr, printed_nodes, pn_make(n, jsf_PrintComments(pr, S("!")), false, false));
        jsf_push(pr, K_expression);
        member_chain_rec(pr, printed_nodes);
        jsf_pop(pr);
    } else {
        pn_push(pr, printed_nodes, pn_make(n, jsf_Print(pr), false, false));
    }
}

// A group: a run of printed_nodes (the C++ std::vector<PrintedNode>; the
// groups are consecutive runs of printed_nodes).
typedef struct ChainGroup {
    const PrintedNode *items;
    size_t len;
} ChainGroup;

static JsfDoc *chain_print_group(JsfPrinter *pr, ChainGroup g) {
    JsfParts ps = {0};
    for (size_t k = 0; k < g.len; k++) PUSH(ps, g.items[k].printed);
    if (g.len && g.items[g.len - 1].needs_parens) {
        JsfParts wrapped = {0};
        PUSH(wrapped, S("("));
        jdoc_push_all(pr->a, &wrapped, &ps);
        PUSH(wrapped, S(")"));
        return cat_parts(pr, &wrapped);
    }
    return cat_parts(pr, &ps);
}

static JsfDoc *chain_print_indented_group(JsfPrinter *pr, const ChainGroup *groups, size_t ngroups, size_t from) {
    if (from >= ngroups) return NULL;
    JsfParts gs = {0};
    for (size_t k = from; k < ngroups; k++) PUSH(gs, chain_print_group(pr, groups[k]));
    return INDENT(CAT(HARDLINE, jdoc_join(pr->a, HARDLINE, &gs)));
}

JsfDoc *jsf_PrintMemberChain(JsfPrinter *pr) {
    JsNode *top = jsf_node(pr);
    if (top->type == JSN_ChainExpression) {
        jsf_push(pr, K_expression);
        JsfDoc *d = jsf_PrintMemberChain(pr);
        jsf_pop(pr);
        return d;
    }
    JsNode *p = jsf_parent(pr);
    const bool is_expression_statement =
        (p->type == JSN_ChainExpression ? jsf_grandparent(pr) : p)->type == JSN_ExpressionStatement;

    PrintedNodes printed_nodes = {0};  // built in reverse, flipped at the end

    // Prettier unshifts the outer call, then the recursion unshifts ever
    // deeper nodes: [innermost, ..., outer call]. Push and reverse.
    JsNode *n = top;
    {
        JsfDoc *optional = jsf_PrintOptionalToken(pr);
        JsfDoc *type_params = jsf_PrintFunctionTypeParameters(pr);
        JsfDoc *call_args = jsf_PrintCallArguments(pr);
        pn_push(pr, &printed_nodes, pn_make(n, CAT(optional, type_params, call_args), false, false));
    }
    if (jn_callee(n)) {
        jsf_push(pr, K_callee);
        member_chain_rec(pr, &printed_nodes);
        jsf_pop(pr);
    }
    for (size_t a = 0, b = printed_nodes.len; a + 1 < b; a++, b--) {
        PrintedNode t = printed_nodes.items[a];
        printed_nodes.items[a] = printed_nodes.items[b - 1];
        printed_nodes.items[b - 1] = t;
    }
    const PrintedNode *pn = printed_nodes.items;
    const size_t pn_len = printed_nodes.len;

    // groups: at most one per printed node (plus the first).
    ChainGroup *groups = arena_alloc(&pr->a->mem, (pn_len + 1) * sizeof *groups);
    size_t ngroups = 0;
    // current: a run of pn starting at cur_start (the pushes into it are
    // always the next printed node).
    size_t cur_start = 0, cur_len = 1;
    size_t i = 1;
    for (; i < pn_len; ++i) {
        const JsNode *x = pn[i].node;
        if (x->type == JSN_TSNonNullExpression || jsf_IsCallExpression(x) ||
            (jsf_IsMemberExpression(x) && jn_has(x, JS_FLAG_COMPUTED) && jsf_IsNumericLiteral(jn_property(x)))) {
            cur_len++;
        } else {
            break;
        }
    }
    if (!jsf_IsCallExpression(pn[0].node)) {
        for (; i + 1 < pn_len; ++i) {
            if (jsf_IsMemberish(pn[i].node) && jsf_IsMemberish(pn[i + 1].node)) {
                cur_len++;
            } else {
                break;
            }
        }
    }
#define PUSH_CURRENT() (groups[ngroups].items = pn + cur_start, groups[ngroups].len = cur_len, ngroups++)
#define CLEAR_CURRENT(next) (cur_start = (next), cur_len = 0)
    PUSH_CURRENT();
    CLEAR_CURRENT(i);
    bool has_seen_call = false;
    for (; i < pn_len; ++i) {
        const JsNode *x = pn[i].node;
        if (has_seen_call && jsf_IsMemberish(x)) {
            if (jn_has(x, JS_FLAG_COMPUTED) && jsf_IsNumericLiteral(jn_property(x))) {
                cur_len++;
                continue;
            }
            PUSH_CURRENT();
            CLEAR_CURRENT(i);
            has_seen_call = false;
        }
        if (jsf_IsCallExpression(x) || x->type == JSN_ImportExpression) has_seen_call = true;
        cur_len++;
        if (jsf_HasComment(pr, x, JSF_C_TRAILING, NULL, NULL)) {
            PUSH_CURRENT();
            CLEAR_CURRENT(i + 1);
            has_seen_call = false;
        }
    }
    if (cur_len != 0) PUSH_CURRENT();
#undef PUSH_CURRENT
#undef CLEAR_CURRENT

    // shouldNotWrap
    bool should_merge = false;
    if (ngroups >= 2 && !jsf_HasComment(pr, groups[1].items[0].node, 0, NULL, NULL)) {
        const bool has_computed = groups[1].len != 0 && jn_has(groups[1].items[0].node, JS_FLAG_COMPUTED) &&
                                  groups[1].items[0].node->type == JSN_MemberExpression;
        if (groups[0].len == 1) {
            const JsNode *first = groups[0].items[0].node;
            should_merge = first->type == JSN_ThisExpression ||
                           (first->type == JSN_Identifier &&
                            (IsFactory(first->str) ||
                             (is_expression_statement &&
                              jdoc_utf16_length(first->str) <= (size_t)pr->opts->indent) ||
                             has_computed));
        } else {
            const JsNode *last = groups[0].items[groups[0].len - 1].node;
            should_merge = jsf_IsMemberExpression(last) && jn_property(last)->type == JSN_Identifier &&
                           (IsFactory(jn_property(last)->str) || has_computed);
        }
    }

    JsfParts printed_groups = {0};
    for (size_t g = 0; g < ngroups; g++) PUSH(printed_groups, chain_print_group(pr, groups[g]));
    JsfDoc *one_line = cat_parts(pr, &printed_groups);

    const size_t cutoff = should_merge ? 3 : 2;
    PrintedNodes flat = {0};
    for (size_t g = 0; g < ngroups; g++) {
        for (size_t k = 0; k < groups[g].len; k++) pn_push(pr, &flat, groups[g].items[k]);
    }
    bool node_has_comment = false;
    for (size_t k = 1; k + 1 < flat.len; k++) {
        if (jsf_HasComment(pr, flat.items[k].node, JSF_C_LEADING, NULL, NULL)) node_has_comment = true;
    }
    for (size_t k = 0; k + 1 < flat.len; k++) {
        if (jsf_HasComment(pr, flat.items[k].node, JSF_C_TRAILING, NULL, NULL)) node_has_comment = true;
    }
    if (ngroups > cutoff && groups[cutoff].len != 0 &&
        jsf_HasComment(pr, groups[cutoff].items[0].node, JSF_C_LEADING, NULL, NULL)) {
        node_has_comment = true;
    }

    bool any_trailing_empty = false;
    for (size_t g = 0; g < ngroups; g++) {
        if (groups[g].len != 0 && groups[g].items[groups[g].len - 1].has_trailing_empty_line) any_trailing_empty = true;
    }
    if (ngroups <= cutoff && !node_has_comment && !any_trailing_empty) {
        if (jsf_IsLongCurriedCallExpression(pr)) return one_line;
        return GROUP(one_line);
    }

    const ChainGroup before_indent = groups[should_merge ? 1 : 0];
    const JsNode *last_before_indent = before_indent.items[before_indent.len - 1].node;
    const bool empty_line_before_indent =
        !jsf_IsCallExpression(last_before_indent) && should_insert_empty_line_after(pr, last_before_indent);

    JsfDoc *g0 = chain_print_group(pr, groups[0]);
    JsfDoc *g1 = should_merge ? chain_print_group(pr, groups[1]) : NULL;
    JsfDoc *rest = chain_print_indented_group(pr, groups, ngroups, should_merge ? 2 : 1);
    JsfDoc *expanded = CAT(g0, g1, empty_line_before_indent ? HARDLINE : NULL, rest);

    JsfNodes call_expressions = {0};
    for (size_t k = 0; k < pn_len; k++) {
        if (jsf_IsCallExpression(pn[k].node)) jsf_nodes_push(pr, &call_expressions, pn[k].node);
    }

    bool complex_args = false;
    if (call_expressions.len > 2) {
        for (size_t c = 0; c < call_expressions.len && !complex_args; c++) {
            const JsfNodes cargs = jsf_GetCallArguments(pr, call_expressions.items[c]);
            for (size_t k = 0; k < cargs.len; k++) {
                if (!jsf_IsSimpleCallArgument(pr, cargs.items[k], 2)) {
                    complex_args = true;
                    break;
                }
            }
        }
    }
    bool head_breaks = false;
    for (size_t k = 0; k + 1 < printed_groups.len; k++) {
        if (WILL_BREAK(printed_groups.items[k])) head_breaks = true;
    }

    // lastGroupWillBreakAndOtherCallsAreFunctionArguments (evaluated last, as
    // the C++ || chain did)
    bool use_expanded = node_has_comment || complex_args || head_breaks;
    if (!use_expanded) {
        const ChainGroup last_group = groups[ngroups - 1];
        const JsNode *last_node = last_group.items[last_group.len - 1].node;
        JsfDoc *last_doc = printed_groups.items[printed_groups.len - 1];
        if (jsf_IsCallExpression(last_node) && WILL_BREAK(last_doc)) {
            for (size_t k = 0; k + 1 < call_expressions.len && !use_expanded; k++) {
                const JsfNodes cargs = jsf_GetCallArguments(pr, call_expressions.items[k]);
                for (size_t m = 0; m < cargs.len; m++) {
                    if (jsf_IsFunctionOrArrow(cargs.items[m])) {
                        use_expanded = true;
                        break;
                    }
                }
            }
        }
    }

    JsfDoc *result;
    if (use_expanded) {
        result = GROUP(expanded);
    } else {
        result = CAT(WILL_BREAK(one_line) || empty_line_before_indent ? pr->a->break_parent : NULL,
                     COND_GROUP(one_line, expanded));
    }
    return jdoc_label(pr->a, JSF_LABEL_MEMBER_CHAIN, result);
}

// ---------------------------------------------------------------- call-arguments.js

bool jsf_CouldExpandArg(JsfPrinter *pr, const JsNode *arg, bool arrow_chain_recursion) {
    if (jsf_IsObjectExpression(arg) && (jn_properties(arg).count != 0 || jsf_HasComment(pr, arg, 0, NULL, NULL))) {
        return true;
    }
    if (jsf_IsArrayExpression(arg) && (jn_elements(arg).count != 0 || jsf_HasComment(pr, arg, 0, NULL, NULL))) {
        return true;
    }
    if ((arg->type == JSN_TSTypeAssertion || jsf_IsBinaryCastExpression(arg)) &&
        jsf_CouldExpandArg(pr, jn_expression(arg), false)) {
        return true;
    }
    if (arg->type == JSN_FunctionExpression) return true;
    if (arg->type == JSN_ArrowFunctionExpression) {
        const JsNode *b = jn_body(arg);
        const JsNode *rt = jn_returnType(arg);
        bool ok = !rt || !jn_typeAnnotation(rt) || jn_typeAnnotation(rt)->type != JSN_TSTypeReference;
        if (!ok && b->type == JSN_BlockStatement) {
            bool any_non_empty = false;
            const JsNodeList *body = &jn_body_list(b);
            for (uint32_t i = 0; i < body->count; i++) {
                if (body->items[i]->type != JSN_EmptyStatement) {
                    any_non_empty = true;
                    break;
                }
            }
            ok = any_non_empty || jsf_HasComment(pr, b, JSF_C_DANGLING, NULL, NULL);
        }
        if (!ok) return false;
        return b->type == JSN_BlockStatement ||
               (b->type == JSN_ArrowFunctionExpression && jsf_CouldExpandArg(pr, b, true)) ||
               jsf_IsObjectExpression(b) || jsf_IsArrayExpression(b) ||
               (!arrow_chain_recursion && (jsf_IsCallExpression(b) || b->type == JSN_ConditionalExpression)) ||
               jsf_IsJsxElement(b);
    }
    return false;
}

static bool pred_no_newline_before(JsfComment *c, void *ctx) {
    JsfPrinter *pr = ctx;
    return !jsf_HasNewline(pr, c->start, true);
}

bool jsf_IsConciselyPrintedArray(JsfPrinter *pr, const JsNode *n) {
    if (!jsf_IsArrayExpression(n) || jn_elements(n).count <= 1) return false;
    const JsNodeList *els = &jn_elements(n);
    for (uint32_t i = 0; i < els->count; i++) {
        JsNode *e = els->items[i];
        if (!e) return false;
        if (!(jsf_IsNumericLiteral(e) ||
              (jsf_IsSignedNumericLiteral(e) && !jsf_HasComment(pr, jn_argument(e), 0, NULL, NULL)))) {
            return false;
        }
        if (jsf_HasComment(pr, e, JSF_C_TRAILING | JSF_C_LINE, pred_no_newline_before, pr)) return false;
    }
    return true;
}

bool jsf_ShouldExpandLastArg(JsfPrinter *pr, const JsfNodes *args, const JsfParts *arg_docs) {
    (void)arg_docs;
    const JsNode *last = args->items[args->len - 1];
    const JsNode *pen = args->len >= 2 ? args->items[args->len - 2] : NULL;
    return !jsf_HasComment(pr, last, JSF_C_LEADING, NULL, NULL) &&
           !jsf_HasComment(pr, last, JSF_C_TRAILING, NULL, NULL) && jsf_CouldExpandArg(pr, last, false) &&
           (!pen || pen->type != last->type) &&
           (args->len != 2 || pen->type != JSN_ArrowFunctionExpression || !jsf_IsArrayExpression(last)) &&
           !(args->len > 1 && jsf_IsConciselyPrintedArray(pr, last));
}

bool jsf_IsHopefullyShortCallArgument(JsfPrinter *pr, const JsNode *n) {
    if (n->type == JSN_ParenthesizedExpression) return jsf_IsHopefullyShortCallArgument(pr, jn_expression(n));
    if (jsf_IsBinaryCastExpression(n)) {
        const JsNode *t = jn_typeAnnotation(n);
        if (t->type == JSN_TSArrayType) {
            t = jn_elementType(t);
            if (t->type == JSN_TSArrayType) t = jn_elementType(t);
        }
        if (t->type == JSN_TSTypeReference && jn_typeArguments(t) && jn_params(jn_typeArguments(t)).count == 1) {
            t = jn_params(jn_typeArguments(t)).items[0];
        }
        return jsf_IsSimpleType(t) && jsf_IsSimpleCallArgument(pr, jn_expression(n), 1);
    }
    if (jsf_IsCallLikeExpression(n)) {
        const JsfNodes args = jsf_GetCallArguments(pr, n);
        if (args.len > 1) return false;
    }
    if (jsf_IsBinaryish(n)) {
        return jsf_IsSimpleCallArgument(pr, jn_left(n), 1) && jsf_IsSimpleCallArgument(pr, jn_right(n), 1);
    }
    return jsf_IsRegExpLiteral(n) || jsf_IsSimpleCallArgument(pr, n, 2);
}

bool jsf_ShouldExpandFirstArg(JsfPrinter *pr, const JsfNodes *args) {
    if (args->len != 2) return false;
    const JsNode *first = args->items[0];
    const JsNode *second = args->items[1];
    return !jsf_HasComment(pr, first, 0, NULL, NULL) &&
           (first->type == JSN_FunctionExpression ||
            (first->type == JSN_ArrowFunctionExpression && jn_body(first)->type == JSN_BlockStatement)) &&
           second->type != JSN_FunctionExpression && second->type != JSN_ArrowFunctionExpression &&
           second->type != JSN_ConditionalExpression && jsf_IsHopefullyShortCallArgument(pr, second) &&
           !jsf_CouldExpandArg(pr, second, false);
}

static bool react_hook_valid(JsfPrinter *pr, const JsfNodes *args, size_t base) {
    const JsNode *fn = args->items[base];
    const JsNode *deps = args->items[base + 1];
    if (!(fn->type == JSN_ArrowFunctionExpression && jn_params(fn).count == 0 &&
          jn_body(fn)->type == JSN_BlockStatement && deps->type == JSN_ArrayExpression)) {
        return false;
    }
    for (size_t i = 0; i < args->len; i++) {
        if (jsf_HasComment(pr, args->items[i], 0, NULL, NULL)) return false;
    }
    return true;
}

bool jsf_IsReactHookCallWithDepsArray(JsfPrinter *pr, const JsfNodes *args) {
    if (args->len == 2) return react_hook_valid(pr, args, 0);
    if (args->len == 3) return args->items[0]->type == JSN_Identifier && react_hook_valid(pr, args, 1);
    return false;
}

typedef struct ReactHookCtx {
    JsfParts *parts;
    size_t last_index;
} ReactHookCtx;

static void react_hook_arg(JsfPrinter *pr, int i, void *vctx) {
    ReactHookCtx *ctx = vctx;
    JsfDoc *d = jsf_MainPrint(pr, NULL);
    PUSH(*ctx->parts, d);
    if ((size_t)i != ctx->last_index) PUSH(*ctx->parts, S(", "));
}

typedef struct PrintArgsCtx {
    JsfParts *printed_args;
    size_t last_index;
    bool any_arg_empty_line;
} PrintArgsCtx;

static void print_call_arg(JsfPrinter *pr, int i, void *vctx) {
    PrintArgsCtx *ctx = vctx;
    JsNode *arg = jsf_node(pr);
    JsfDoc *d = jsf_MainPrint(pr, NULL);
    if ((size_t)i == ctx->last_index) {
    } else if (jsf_IsNextLineEmpty(pr, arg)) {
        ctx->any_arg_empty_line = true;
        d = CAT(d, S(","), HARDLINE, HARDLINE);
    } else {
        d = CAT(d, S(","), LINE);
    }
    PUSH(*ctx->printed_args, d);
}

static JsfDoc *all_args_broken_out(JsfPrinter *pr, const JsfParts *printed_args, JsfDoc *trailing_comma) {
    JsfParts inner = {0};
    PUSH(inner, LINE);
    jdoc_push_all(pr->a, &inner, printed_args);
    return GROUPB(CAT(S("("), INDENT(cat_parts(pr, &inner)), trailing_comma, LINE, S(")")), true);
}

// state(f) for an expanded first argument: ["(", f, ", ", ...tail, ")"].
static JsfDoc *first_arg_state(JsfPrinter *pr, JsfDoc *f, const JsfParts *tail) {
    JsfParts s = {0};
    PUSH(s, S("("));
    PUSH(s, f);
    PUSH(s, S(", "));
    jdoc_push_all(pr->a, &s, tail);
    PUSH(s, S(")"));
    return cat_parts(pr, &s);
}

// state(l) for an expanded last argument: ["(", ...head, l, ")"].
static JsfDoc *last_arg_state(JsfPrinter *pr, JsfDoc *l, const JsfParts *head) {
    JsfParts s = {0};
    PUSH(s, S("("));
    jdoc_push_all(pr->a, &s, head);
    PUSH(s, l);
    PUSH(s, S(")"));
    return cat_parts(pr, &s);
}

JsfDoc *jsf_PrintCallArguments(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const JsfNodes args = jsf_GetCallArguments(pr, n);
    if (args.len == 0) {
        JsfDoc *dangling = jsf_PrintDanglingComments(pr, false, NULL, NULL, K_None);
        return CAT(S("("), dangling, S(")"));
    }
    const size_t last_index = args.len - 1;

    if (jsf_IsReactHookCallWithDepsArray(pr, &args)) {
        JsfParts parts = {0};
        PUSH(parts, S("("));
        ReactHookCtx rctx = {&parts, last_index};
        jsf_IterateCallArgumentsPath(pr, react_hook_arg, &rctx);
        PUSH(parts, S(")"));
        return cat_parts(pr, &parts);
    }

    JsfParts printed_args = {0};
    PrintArgsCtx actx = {&printed_args, last_index, false};
    jsf_IterateCallArgumentsPath(pr, print_call_arg, &actx);
    const bool any_arg_empty_line = actx.any_arg_empty_line;

    JsfDoc *trailing_comma = n->type != JSN_ImportExpression && n->type != JSN_TSImportType &&
                                     pr->opts->trailing_comma_all
                                 ? S(",")
                                 : NULL;
    if (n->type == JSN_TSImportType && args.len == 1 && jsf_IsStringLiteral(args.items[0]) &&
        !jsf_HasComment(pr, args.items[0], 0, NULL, NULL)) {
        JsfParts g = {0};
        PUSH(g, S("("));
        jdoc_push_all(pr->a, &g, &printed_args);
        PUSH(g, IFBREAK(trailing_comma, NULL));
        PUSH(g, S(")"));
        return GROUP(cat_parts(pr, &g));
    }

    if (any_arg_empty_line ||
        (jsf_parent(pr)->type != JSN_Decorator && jsf_IsFunctionCompositionArgs(pr, &args))) {
        return all_args_broken_out(pr, &printed_args, trailing_comma);
    }

    if (jsf_ShouldExpandFirstArg(pr, &args)) {
        JsfParts tail = jdoc_parts_of(pr->a, printed_args.items + 1, printed_args.len - 1);
        for (size_t k = 0; k < tail.len; k++) {
            if (WILL_BREAK(tail.items[k])) return all_args_broken_out(pr, &printed_args, trailing_comma);
        }
        JsfArgs a = {false, false, JSF_LAYOUT_NONE};
        a.expand_first = true;
        JsfDoc *first = jsf_PrintCallArgument(pr, 0, &a);
        if (pr->bailout) {  // catch (const ArgExpansionBailout&)
            pr->bailout = false;
            return all_args_broken_out(pr, &printed_args, trailing_comma);
        }
        if (WILL_BREAK(first)) {
            JsfDoc *s0 = first_arg_state(pr, GROUPB(first, true), &tail);
            JsfDoc *broken = all_args_broken_out(pr, &printed_args, trailing_comma);
            return CAT(pr->a->break_parent, COND_GROUP(s0, broken));
        }
        JsfDoc *s0 = first_arg_state(pr, first, &tail);
        JsfDoc *s1 = first_arg_state(pr, GROUPB(first, true), &tail);
        JsfDoc *broken = all_args_broken_out(pr, &printed_args, trailing_comma);
        return COND_GROUP(s0, s1, broken);
    }

    if (jsf_ShouldExpandLastArg(pr, &args, &printed_args)) {
        JsfParts head = jdoc_parts_of(pr->a, printed_args.items, printed_args.len - 1);
        for (size_t k = 0; k < head.len; k++) {
            if (WILL_BREAK(head.items[k])) return all_args_broken_out(pr, &printed_args, trailing_comma);
        }
        JsfArgs a = {false, false, JSF_LAYOUT_NONE};
        a.expand_last = true;
        JsfDoc *last = jsf_PrintCallArgument(pr, -1, &a);
        if (pr->bailout) {  // catch (const ArgExpansionBailout&)
            pr->bailout = false;
            return all_args_broken_out(pr, &printed_args, trailing_comma);
        }
        if (WILL_BREAK(last)) {
            JsfDoc *s0 = last_arg_state(pr, GROUPB(last, true), &head);
            JsfDoc *broken = all_args_broken_out(pr, &printed_args, trailing_comma);
            return CAT(pr->a->break_parent, COND_GROUP(s0, broken));
        }
        JsfDoc *s0 = last_arg_state(pr, last, &head);
        JsfDoc *s1 = last_arg_state(pr, GROUPB(last, true), &head);
        JsfDoc *broken = all_args_broken_out(pr, &printed_args, trailing_comma);
        return COND_GROUP(s0, s1, broken);
    }

    JsfParts inner = {0};
    PUSH(inner, SOFTLINE);
    jdoc_push_all(pr->a, &inner, &printed_args);
    JsfDoc *contents = CAT(S("("), INDENT(cat_parts(pr, &inner)), IFBREAK(trailing_comma, NULL), SOFTLINE, S(")"));
    if (jsf_IsLongCurriedCallExpression(pr)) return contents;
    bool any_break = any_arg_empty_line;
    for (size_t k = 0; k < printed_args.len; k++) {
        if (WILL_BREAK(printed_args.items[k])) any_break = true;
    }
    return GROUPB(contents, any_break);
}

// ---------------------------------------------------------------- assignment.js

static bool IsAssignment(const JsNode *n) { return jsf_Is(n, JSN_AssignmentExpression); }
static bool IsAssignmentOrVariableDeclarator(const JsNode *n) {
    return IsAssignment(n) || jsf_Is(n, JSN_VariableDeclarator);
}

bool jsf_IsComplexDestructuring(const JsfPrinter *pr, const JsNode *n) {
    (void)pr;
    if (!IsAssignmentOrVariableDeclarator(n)) return false;
    const JsNode *left = n->kid[0];  // left / id
    if (!jsf_Is(left, JSN_ObjectPattern) || jn_properties(left).count <= 2) return false;
    const JsNodeList *props = &jn_properties(left);
    for (uint32_t i = 0; i < props->count; i++) {
        const JsNode *p = props->items[i];
        if (jsf_IsObjectProperty(p) &&
            (!jn_has(p, JS_FLAG_SHORTHAND) || jsf_Is(jn_value(p), JSN_AssignmentPattern))) {
            return true;
        }
    }
    return false;
}

bool jsf_IsObjectPropertyWithShortKey(JsfPrinter *pr, const JsNode *n, JsfDoc *key_doc) {
    if (!jsf_IsObjectProperty(n)) return false;
    JsfDoc *d = jdoc_clean_doc(pr->a, key_doc);
    if (d && d->kind != JSF_DOC_STRING) return false;
    const int w = d ? jdoc_string_width(d->str) : 0;
    return w < pr->opts->indent + 3;
}

static const JsNodeList *TypeArgsOf(const JsNode *n) {
    const JsNode *t = jn_typeArguments(n) ? jn_typeArguments(n) : jn_typeParameters(n);
    return t ? &jn_params(t) : NULL;
}

bool jsf_IsCallExpressionWithComplexTypeArguments(JsfPrinter *pr, const JsNode *n) {
    const JsNodeList *args = jn_typeArguments(n) ? &jn_params(jn_typeArguments(n)) : NULL;
    if (!args || args->count == 0) return false;
    if (args->count > 1) return true;
    const JsNode *first = args->items[0];
    if (jsf_IsUnionType(first) || first->type == JSN_TSIntersectionType || first->type == JSN_TSTypeLiteral) {
        return true;
    }
    return WILL_BREAK(jsf_PrintKey(pr, K_typeArguments));
}

static bool poorly_breakable_in(JsfPrinter *pr, JsfKey k) {
    jsf_push(pr, k);
    const bool r = jsf_IsPoorlyBreakableMemberOrCallChain(pr, true);
    jsf_pop(pr);
    return r;
}

bool jsf_IsPoorlyBreakableMemberOrCallChain(JsfPrinter *pr, bool deep) {
    JsNode *n = jsf_node(pr);
    if (n->type == JSN_ChainExpression || n->type == JSN_TSNonNullExpression) return poorly_breakable_in(pr, K_expression);
    if (jsf_IsCallExpression(n)) {
        JsfDoc *doc = jsf_PrintCallExpression(pr);
        if (jsf_HasLabel(doc, JSF_LABEL_MEMBER_CHAIN)) return false;
        const JsfNodes args = jsf_GetCallArguments(pr, n);
        const bool poorly = args.len == 0 || (args.len == 1 && jsf_IsLoneShortArgument(pr, args.items[0]));
        if (!poorly) return false;
        if (jsf_IsCallExpressionWithComplexTypeArguments(pr, n)) return false;
        return poorly_breakable_in(pr, K_callee);
    }
    if (jsf_IsMemberExpression(n)) return poorly_breakable_in(pr, K_object);
    return deep && (n->type == JSN_Identifier || n->type == JSN_ThisExpression);
}

static bool IsGenericType(const JsNode *t) {
    switch (t->type) {
        case JSN_TSFunctionType:
            return jn_typeParameters(t) != NULL;
        case JSN_TSTypeReference:
            return jn_typeArguments(t) != NULL;
        default:
            return false;
    }
}

bool jsf_ShouldBreakAfterOperator(JsfPrinter *pr, bool has_short_key) {
    JsNode *right = jsf_node(pr);
    if (jsf_IsBinaryish(right) && !jsf_ShouldInlineLogicalExpression(right)) return true;
    switch (right->type) {
        case JSN_SequenceExpression:
            return true;
        case JSN_TSConditionalType:
            if (IsGenericType(jn_checkType(right)) || IsGenericType(jn_extendsType(right))) return true;
            break;
        case JSN_ConditionalExpression: {
            const JsNode *test = jn_test(right);
            return jsf_IsBinaryish(test) && !jsf_ShouldInlineLogicalExpression(test);
        }
        case JSN_ClassExpression:
            return jn_decorators(right).count != 0;
        default:
            break;
    }
    if (has_short_key) return false;
    size_t nkeys = 0;
    JsNode *n = right;
    while (true) {
        if (n->type == JSN_UnaryExpression || n->type == JSN_AwaitExpression ||
            (n->type == JSN_YieldExpression && jn_argument(n))) {
            n = jn_argument(n);
            nkeys++;
        } else if (n->type == JSN_TSNonNullExpression) {
            n = jn_expression(n);
            nkeys++;
        } else {
            break;
        }
    }
    if (jsf_IsStringLiteral(n)) return true;
    // path.call(() => isPoorlyBreakableMemberOrCallChain(...), ...keys)
    JsfKey *keys = nkeys ? arena_alloc(&pr->a->mem, nkeys * sizeof *keys) : NULL;
    n = right;
    for (size_t k = 0; k < nkeys; k++) {
        if (n->type == JSN_TSNonNullExpression) {
            keys[k] = K_expression;
            n = jn_expression(n);
        } else {
            keys[k] = K_argument;
            n = jn_argument(n);
        }
    }
    for (size_t k = 0; k < nkeys; k++) jsf_push(pr, keys[k]);
    const bool r = jsf_IsPoorlyBreakableMemberOrCallChain(pr, false);
    for (size_t k = 0; k < nkeys; k++) jsf_pop(pr);
    return r;
}

static bool IsComplexTypeAliasParams(const JsNode *n) {
    if (n->type != JSN_TSTypeAliasDeclaration || !jn_typeParameters(n)) return false;
    const JsNodeList *ps = &jn_params(jn_typeParameters(n));
    if (ps->count <= 1) return false;
    for (uint32_t i = 0; i < ps->count; i++) {
        const JsNode *q = ps->items[i];
        if (jn_constraint(q) || jn_defaultType(q)) return true;
    }
    return false;
}

static bool HasComplexTypeAnnotation(const JsNode *n) {
    if (n->type != JSN_VariableDeclarator) return false;
    const JsNode *ta = jn_typeAnnotation(jn_id(n));
    if (!ta || !jn_typeAnnotation(ta)) return false;
    const JsNode *t = jn_typeAnnotation(ta);
    if (t->type != JSN_TSTypeReference) return false;
    const JsNodeList *ps = TypeArgsOf(t);
    if (!ps || ps->count <= 1) return false;
    for (uint32_t i = 0; i < ps->count; i++) {
        const JsNode *q = ps->items[i];
        if (q->type == JSN_TSConditionalType) return true;
        if (q->type == JSN_TSTypeReference) {
            const JsNodeList *qs = TypeArgsOf(q);
            if (qs && qs->count != 0) return true;
        }
    }
    return false;
}

static bool m_is_assignment(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return IsAssignment(x);
}
static bool m_is_assignment_or_declarator(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return IsAssignmentOrVariableDeclarator(x);
}
static bool m_chain_head(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    const bool is_tail = *(const bool *)ctx;
    return !is_tail || (x->type != JSN_ExpressionStatement && x->type != JSN_VariableDeclaration);
}

JsfLayout jsf_ChooseLayout(JsfPrinter *pr, JsfDoc *left_doc, JsfKey right_key) {
    JsNode *n = jsf_node(pr);
    JsNode *right = jsf_Child(n, right_key);
    if (!right) return JSF_LAYOUT_ONLY_LEFT;
    bool is_tail = !IsAssignment(right);
    const JsfPathPredFn preds[] = {
        {m_is_assignment, NULL}, {m_is_assignment_or_declarator, NULL}, {m_chain_head, &is_tail}};
    const bool chain = jsf_Match(pr, preds, 3);
    if (chain) {
        if (!is_tail) return JSF_LAYOUT_CHAIN;
        return right->type == JSN_ArrowFunctionExpression && jn_body(right)->type == JSN_ArrowFunctionExpression
                   ? JSF_LAYOUT_CHAIN_TAIL_ARROW_CHAIN
                   : JSF_LAYOUT_CHAIN_TAIL;
    }
    const bool head_of_long_chain = !is_tail && IsAssignment(jn_right(right));
    if (head_of_long_chain || jsf_HasLeadingOwnLineComment(pr, right)) return JSF_LAYOUT_BREAK_AFTER_OPERATOR;
    if (n->type == JSN_ImportAttribute ||
        (right->type == JSN_CallExpression && jsf_Is(jn_callee(right), JSN_Identifier) &&
         sv_eq_cstr(jn_callee(right)->str, "require"))) {
        return JSF_LAYOUT_NEVER_BREAK_AFTER_OPERATOR;
    }
    const bool can_break_left = jdoc_can_break(pr->a, left_doc);
    if (jsf_IsComplexDestructuring(pr, n) || HasComplexTypeAnnotation(n) ||
        (n->type == JSN_VariableDeclarator && jsf_Is(jn_init(n), JSN_ArrowFunctionExpression) && can_break_left)) {
        return JSF_LAYOUT_BREAK_LHS;
    }
    const bool has_short_key = jsf_IsObjectPropertyWithShortKey(pr, n, left_doc);
    jsf_push(pr, right_key);
    const bool break_after_op = jsf_ShouldBreakAfterOperator(pr, has_short_key);
    jsf_pop(pr);
    if (break_after_op) return JSF_LAYOUT_BREAK_AFTER_OPERATOR;
    if (IsComplexTypeAliasParams(n)) return JSF_LAYOUT_BREAK_LHS;
    if (!can_break_left &&
        (has_short_key || right->type == JSN_TemplateLiteral || right->type == JSN_TaggedTemplateExpression ||
         jsf_IsBooleanLiteral(right) || jsf_IsNumericLiteral(right) || right->type == JSN_ClassExpression)) {
        return JSF_LAYOUT_NEVER_BREAK_AFTER_OPERATOR;
    }
    return JSF_LAYOUT_FLUID;
}

JsfDoc *jsf_PrintAssignment(JsfPrinter *pr, JsfDoc *left, JsfDoc *op, JsfKey right_key) {
    const JsfLayout layout = jsf_ChooseLayout(pr, left, right_key);
    JsfDoc *right = NULL;
    if (jsf_Child(jsf_node(pr), right_key)) {
        JsfArgs a = {false, false, JSF_LAYOUT_NONE};
        a.layout = (uint8_t)layout;
        right = jsf_PrintArgs(pr, right_key, &a);
    }
    switch (layout) {
        case JSF_LAYOUT_BREAK_AFTER_OPERATOR:
            return GROUP(CAT(GROUP(left), op, GROUP(INDENT(CAT(LINE, right)))));
        case JSF_LAYOUT_NEVER_BREAK_AFTER_OPERATOR:
            return GROUP(CAT(GROUP(left), op, S(" "), right));
        case JSF_LAYOUT_FLUID: {
            const JsfGroupId id = jdoc_new_id(pr->a);
            return GROUP(CAT(GROUP(left), op, jdoc_group(pr->a, INDENT(LINE), false, id), pr->a->line_suffix_boundary,
                             jdoc_indent_if_break(pr->a, right, id, false)));
        }
        case JSF_LAYOUT_BREAK_LHS:
            return GROUP(CAT(left, op, S(" "), GROUP(right)));
        case JSF_LAYOUT_CHAIN:
            return CAT(GROUP(left), op, LINE, right);
        case JSF_LAYOUT_CHAIN_TAIL:
            return CAT(GROUP(left), op, INDENT(CAT(LINE, right)));
        case JSF_LAYOUT_CHAIN_TAIL_ARROW_CHAIN:
            return CAT(GROUP(left), op, right);
        case JSF_LAYOUT_ONLY_LEFT:
        case JSF_LAYOUT_NONE:
        default:
            return left;
    }
}

JsfDoc *jsf_PrintAssignmentExpression(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *left = jsf_PrintKey(pr, K_left);
    return jsf_PrintAssignment(pr, left, CAT(S(" "), SV(n->op)), K_right);
}

JsfDoc *jsf_PrintVariableDeclarator(JsfPrinter *pr) {
    JsfDoc *id = jsf_PrintKey(pr, K_id);
    return jsf_PrintAssignment(pr, id, S(" ="), K_init);
}

// ---------------------------------------------------------------- binaryish.js

bool jsf_ShouldInlineLogicalExpression(const JsNode *n) {
    if (n->type != JSN_LogicalExpression) return false;
    const JsNode *r = jn_right(n);
    if (jsf_IsObjectExpression(r) && jn_properties(r).count != 0) return true;
    if (jsf_IsArrayExpression(r) && jn_elements(r).count != 0) return true;
    return jsf_IsJsxElement(r);
}

JsfParts jsf_PrintBinaryishExpressions(JsfPrinter *pr, bool is_nested, bool is_inside_parens) {
    JsNode *n = jsf_node(pr);
    if (!jsf_IsBinaryish(n)) {
        JsfParts one = {0};
        PUSH(one, GROUP(jsf_Print(pr)));
        return one;
    }
    JsfParts parts = {0};
    if (jsf_IsBinaryish(jn_left(n)) && jsf_ShouldFlatten(n->op, jn_left(n)->op)) {
        jsf_push(pr, K_left);
        parts = jsf_PrintBinaryishExpressions(pr, true, is_inside_parens);
        jsf_pop(pr);
    } else {
        PUSH(parts, GROUP(jsf_PrintKey(pr, K_left)));
    }
    const bool should_inline = jsf_ShouldInlineLogicalExpression(n);
    JsfDoc *right;
    if (should_inline) {
        JsfDoc *r;
        if (jsf_HasLeadingOwnLineComment(pr, jn_right(n))) {
            JsfDoc *rd = jsf_PrintKey(pr, K_right);
            r = INDENT(CAT(LINE, rd));
        } else {
            JsfDoc *rd = jsf_PrintKey(pr, K_right);
            r = CAT(S(" "), rd);
        }
        right = CAT(SV(n->op), r);
    } else {
        JsfDoc *rd = jsf_PrintKey(pr, K_right);
        right = CAT(SV(n->op), LINE, rd);
    }
    JsNode *p = jsf_parent(pr);
    const bool should_break = jsf_HasComment(pr, jn_left(n), JSF_C_TRAILING | JSF_C_LINE, NULL, NULL);
    const bool should_group = should_break || (!(is_inside_parens && n->type == JSN_LogicalExpression) &&
                                               p->type != n->type && jn_left(n)->type != n->type &&
                                               jn_right(n)->type != n->type);
    if (should_group) right = GROUPB(right, should_break);
    PUSH(parts, S(" "));
    PUSH(parts, right);
    if (is_nested && jsf_HasComment(pr, n, 0, NULL, NULL)) {
        JsfDoc *printed = jdoc_clean_doc(pr->a, jsf_PrintComments(pr, cat_parts(pr, &parts)));
        if (printed && (printed->kind == JSF_DOC_ARRAY || printed->kind == JSF_DOC_FILL)) {
            return jdoc_parts_of(pr->a, printed->parts, printed->n);
        }
        JsfParts one = {0};
        PUSH(one, printed);
        return one;
    }
    return parts;
}

JsfDoc *jsf_PrintBinaryish(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsNode *p = jsf_parent(pr);
    JsNode *gp = jsf_grandparent(pr);
    const JsfKey k = jsf_key(pr);
    const bool inside_parens =
        k != K_body && (p->type == JSN_IfStatement || p->type == JSN_WhileStatement ||
                        p->type == JSN_SwitchStatement || p->type == JSN_DoWhileStatement);
    JsfParts parts = jsf_PrintBinaryishExpressions(pr, false, inside_parens);
    if (inside_parens) return cat_parts(pr, &parts);
    if ((jsf_IsCallExpression(p) && jn_callee(p) == n) || p->type == JSN_UnaryExpression ||
        (jsf_IsMemberExpression(p) && !jn_has(p, JS_FLAG_COMPUTED))) {
        JsfParts inner = {0};
        PUSH(inner, SOFTLINE);
        jdoc_push_all(pr->a, &inner, &parts);
        return GROUP(CAT(INDENT(cat_parts(pr, &inner)), SOFTLINE));
    }
    const bool should_not_indent =
        p->type == JSN_ReturnStatement || p->type == JSN_ThrowStatement ||
        (p->type == JSN_JSXExpressionContainer && gp->type == JSN_JSXAttribute) ||
        (n == jn_body(p) && p->type == JSN_ArrowFunctionExpression) ||
        (n != jn_body(p) && p->type == JSN_ForStatement) ||
        (p->type == JSN_ConditionalExpression && gp->type != JSN_ReturnStatement &&
         gp->type != JSN_ThrowStatement && !jsf_IsCallExpression(gp)) ||
        p->type == JSN_TemplateLiteral;
    const bool should_indent_if_inlining = p->type == JSN_AssignmentExpression ||
                                           p->type == JSN_VariableDeclarator || p->type == JSN_PropertyDefinition ||
                                           p->type == JSN_TSAbstractPropertyDefinition || jsf_IsObjectProperty(p);
    const bool same_precedence_sub = jsf_IsBinaryish(jn_left(n)) && jsf_ShouldFlatten(n->op, jn_left(n)->op);
    if (should_not_indent || (jsf_ShouldInlineLogicalExpression(n) && !same_precedence_sub) ||
        (!jsf_ShouldInlineLogicalExpression(n) && should_indent_if_inlining)) {
        return GROUP(cat_parts(pr, &parts));
    }
    if (parts.len == 0) return NULL;
    const bool has_jsx = jsf_IsJsxElement(jn_right(n));
    size_t first_group = parts.len;
    for (size_t i = 0; i < parts.len; i++) {
        if (parts.items[i] && parts.items[i]->kind == JSF_DOC_GROUP) {
            first_group = i;
            break;
        }
    }
    const size_t head_len = first_group == parts.len ? 1 : first_group + 1;
    JsfParts head = jdoc_parts_of(pr->a, parts.items, head_len < parts.len ? head_len : parts.len);
    const size_t rest_end = has_jsx ? (parts.len >= 1 ? parts.len - 1 : 0) : parts.len;
    JsfParts rest = {0};
    for (size_t i = head.len; i < rest_end; i++) PUSH(rest, parts.items[i]);
    const JsfGroupId id = jdoc_new_id(pr->a);
    PUSH(head, INDENT(cat_parts(pr, &rest)));
    JsfDoc *chain = jdoc_group(pr->a, cat_parts(pr, &head), false, id);
    if (!has_jsx) return chain;
    return GROUP(CAT(chain, jdoc_indent_if_break(pr->a, parts.items[parts.len - 1], id, false)));
}

// ---------------------------------------------------------------- ternary-old.js

static bool ConditionalChainContainsJsx(JsfPrinter *pr, const JsNode *n) {
    JsfNodes list = {0};
    jsf_nodes_push(pr, &list, (JsNode *)n);
    for (size_t i = 0; i < list.len; i++) {
        const JsNode *cs[3] = {jn_test(list.items[i]), jn_consequent(list.items[i]), jn_alternate(list.items[i])};
        for (int j = 0; j < 3; j++) {
            const JsNode *c = cs[j];
            if (jsf_IsJsxElement(c)) return true;
            if (jsf_Is(c, JSN_ConditionalExpression)) jsf_nodes_push(pr, &list, (JsNode *)c);
        }
    }
    return false;
}

bool jsf_ShouldExtraIndentForConditionalExpression(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (n->type != JSN_ConditionalExpression) return false;
    JsNode *p = NULL;
    JsNode *child = n;
    for (size_t count = 0; !p; count++) {
        JsNode *x = jsf_GetParentNode(pr, count);
        if (!x) return false;
        if ((x->type == JSN_ChainExpression && jn_expression(x) == child) ||
            (jsf_IsCallExpression(x) && jn_callee(x) == child) || (jsf_IsMemberExpression(x) && jn_object(x) == child) ||
            (x->type == JSN_TSNonNullExpression && jn_expression(x) == child)) {
            child = x;
            continue;
        }
        if ((x->type == JSN_NewExpression && jn_callee(x) == child) ||
            (jsf_IsBinaryCastExpression(x) && jn_expression(x) == child)) {
            p = jsf_GetParentNode(pr, count + 1);
            child = x;
            if (!p) return false;
        } else {
            p = x;
        }
    }
    if (child == n) return false;
    switch (p->type) {
        case JSN_AssignmentExpression:
            return jn_right(p) == child;
        case JSN_VariableDeclarator:
            return jn_init(p) == child;
        case JSN_ReturnStatement:
        case JSN_ThrowStatement:
        case JSN_UnaryExpression:
        case JSN_YieldExpression:
        case JSN_AwaitExpression:
            return jn_argument(p) == child;
        default:
            return false;
    }
}

static bool ternary_is_test_of(bool is_cond, const JsNode *parent_node, const JsNode *x) {
    return is_cond ? jn_test(parent_node) == x : (jn_checkType(parent_node) == x || jn_extendsType(parent_node) == x);
}

static JsfDoc *ternary_jsx_wrap(JsfPrinter *pr, JsfDoc *d) {
    return CAT(IFBREAK(S("("), NULL), INDENT(CAT(SOFTLINE, d)), SOFTLINE, IFBREAK(S(")"), NULL));
}

static bool ternary_is_nil(const JsNode *x) {
    return (x->type == JSN_Literal && x->lit == JS_LIT_NULL) ||
           (x->type == JSN_Identifier && sv_eq_cstr(x->str, "undefined"));
}

static JsfDoc *ternary_print_branch(JsfPrinter *pr, JsfKey k) {
    JsfDoc *d = jsf_PrintKey(pr, k);
    return pr->opts->use_tabs ? INDENT(d) : jdoc_align(pr->a, 2, d);
}

static bool pred_block_with_newline(JsfComment *c, void *ctx) {
    JsfPrinter *pr = ctx;
    return jsf_IsBlockComment(c) && jsf_HasNewlineInRange(pr, c->start, c->end);
}

JsfDoc *jsf_PrintTernary(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const bool is_cond = n->type == JSN_ConditionalExpression;
    const JsfKey cons_key = is_cond ? K_consequent : K_trueType;
    const JsfKey alt_key = is_cond ? K_alternate : K_falseType;
    JsNode *consequent = jsf_Child(n, cons_key);
    JsNode *alternate = jsf_Child(n, alt_key);
    JsfParts parts = {0};
    bool jsx_mode = false;
    JsNode *p = jsf_parent(pr);
    const bool is_parent_test = p->type == n->type && ternary_is_test_of(is_cond, p, n);
    bool force_no_indent = p->type == n->type && !is_parent_test;

    JsNode *current = NULL;
    JsNode *previous = NULL;
    size_t i = 0;
    do {
        previous = current ? current : n;
        current = jsf_GetParentNode(pr, i);
        i++;
    } while (current && current->type == n->type && !ternary_is_test_of(is_cond, current, previous));
    JsNode *first_non_conditional_parent = current ? current : p;
    JsNode *last_conditional_parent = previous;

    if (is_cond && (jsf_IsJsxElement(jn_test(n)) || jsf_IsJsxElement(consequent) || jsf_IsJsxElement(alternate) ||
                    ConditionalChainContainsJsx(pr, last_conditional_parent))) {
        jsx_mode = true;
        force_no_indent = true;
        PUSH(parts, S(" ? "));
        {
            JsfDoc *c = jsf_PrintKey(pr, cons_key);
            PUSH(parts, ternary_is_nil(consequent) ? c : ternary_jsx_wrap(pr, c));
        }
        PUSH(parts, S(" : "));
        {
            JsfDoc *a = jsf_PrintKey(pr, alt_key);
            PUSH(parts, alternate->type == n->type || ternary_is_nil(alternate) ? a : ternary_jsx_wrap(pr, a));
        }
    } else {
        const bool cons_cond = consequent->type == n->type;
        JsfDoc *cons = ternary_print_branch(pr, cons_key);
        JsfDoc *alt = ternary_print_branch(pr, alt_key);
        JsfDoc *part = CAT(LINE, S("? "), cons_cond ? IFBREAK(NULL, S("(")) : NULL, cons,
                           cons_cond ? IFBREAK(NULL, S(")")) : NULL, LINE, S(": "), alt);
        const int align = pr->opts->indent - 2 > 0 ? pr->opts->indent - 2 : 0;  // std::max(0, indent - 2)
        PUSH(parts, p->type != n->type || jsf_Child(p, alt_key) == n || is_parent_test
                        ? part
                        : (pr->opts->use_tabs ? jdoc_dedent(pr->a, INDENT(part)) : jdoc_align(pr->a, align, part)));
    }

    bool should_break = false;
    const JsNode *checked[3] = {consequent, alternate, NULL};
    size_t nchecked = 2;
    if (is_cond) {
        checked[nchecked++] = jn_test(n);
    }
    for (size_t c = 0; c < nchecked; c++) {
        if (jsf_HasComment(pr, checked[c], 0, pred_block_with_newline, pr)) should_break = true;
    }
    if (!is_cond) {
        if (jsf_HasComment(pr, jn_checkType(n), 0, pred_block_with_newline, pr)) should_break = true;
        if (jsf_HasComment(pr, jn_extendsType(n), 0, pred_block_with_newline, pr)) should_break = true;
    }
    const bool break_closing_paren = !jsx_mode && jsf_IsMemberExpression(p) && !jn_has(p, JS_FLAG_COMPUTED);
    const bool extra_indent = jsf_ShouldExtraIndentForConditionalExpression(pr);
    // printTernaryTest
    JsfDoc *test;
    if (is_cond) {
        test = jsf_PrintKey(pr, K_test);
    } else {
        JsfDoc *check = jsf_PrintKey(pr, K_checkType);
        JsfDoc *ext = jsf_PrintKey(pr, K_extendsType);
        test = CAT(check, S(" "), S("extends"), S(" "), ext);
    }
    if (p->type == n->type && jsf_Child(p, alt_key) == n) test = jdoc_align(pr->a, 2, test);
    JsfDoc *body = CAT(test, force_no_indent ? cat_parts(pr, &parts) : INDENT(cat_parts(pr, &parts)),
                       is_cond && break_closing_paren && !extra_indent ? SOFTLINE : NULL);
    // maybeGroup
    JsfDoc *result;
    if (p == first_non_conditional_parent) {
        result = GROUPB(body, should_break);
    } else {
        result = should_break ? CAT(body, pr->a->break_parent) : body;
    }
    return is_parent_test || extra_indent ? GROUP(CAT(INDENT(CAT(SOFTLINE, result)), SOFTLINE)) : result;
}

// ---------------------------------------------------------------- function-parameters.js

bool jsf_ShouldHugTheOnlyFunctionParameter(JsfPrinter *pr, const JsNode *n) {
    if (!n) return false;
    const JsNodeList *ps = &jn_params(n);
    if (ps->count != 1) return false;
    const JsNode *q = ps->items[0];
    return !jsf_HasComment(pr, q, 0, NULL, NULL) &&
           (q->type == JSN_ObjectPattern || q->type == JSN_ArrayPattern ||
            (q->type == JSN_Identifier && jn_typeAnnotation(q) && jn_typeAnnotation(q)->type == JSN_TSTypeAnnotation &&
             jsf_IsObjectType(jn_typeAnnotation(jn_typeAnnotation(q)))) ||
            (q->type == JSN_AssignmentPattern &&
             (jn_left(q)->type == JSN_ObjectPattern || jn_left(q)->type == JSN_ArrayPattern) &&
             (jn_right(q)->type == JSN_Identifier ||
              (jsf_IsObjectExpression(jn_right(q)) && jn_properties(jn_right(q)).count == 0) ||
              (jsf_IsArrayExpression(jn_right(q)) && jn_elements(jn_right(q)).count == 0))));
}

static const JsNode *GetReturnTypeNode(const JsNode *fn) {
    if (jn_returnType(fn)) {
        const JsNode *r = jn_returnType(fn);
        if (jn_typeAnnotation(r)) r = jn_typeAnnotation(r);
        return r;
    }
    // functionNode.typeAnnotation (TSMethodSignature/TSFunctionType in older ASTs)
    if (fn->type != JSN_Identifier && jn_typeAnnotation(fn)) return jn_typeAnnotation(fn);
    return NULL;
}

bool jsf_ShouldGroupFunctionParameters(JsfPrinter *pr, const JsNode *fn, JsfDoc *return_type_doc) {
    const JsNode *rt = GetReturnTypeNode(fn);
    if (!rt) return false;
    const JsNode *tp = jn_typeParameters(fn);
    if (tp) {
        const JsNodeList *ps = &jn_params(tp);
        if (ps->count > 1) return false;
        if (ps->count == 1 && (jn_constraint(ps->items[0]) || jn_defaultType(ps->items[0]))) return false;
    }
    return jn_params(fn).count == 1 && (jsf_IsObjectType(rt) || WILL_BREAK(return_type_doc));
}

bool jsf_ShouldBreakFunctionParameters(const JsfPrinter *pr, const JsNode *fn) {
    (void)pr;
    const JsNodeList *ps = &jn_params(fn);
    if (ps->count <= 1) return false;
    for (uint32_t i = 0; i < ps->count; i++) {
        if (ps->items[i]->type == JSN_TSParameterProperty) return true;
    }
    return false;
}

static bool m_decorated_arrow(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_ArrowFunctionExpression && jn_body(x)->type == JSN_BlockStatement;
}
static bool m_decorated_call(JsNode *x, JsfKey k, void *ctx) {
    (void)ctx;
    if (x->type == JSN_CallExpression && k == K_arguments && jn_arguments(x).count == 1 &&
        jn_callee(x)->type == JSN_CallExpression) {
        const JsNode *d = jn_callee(jn_callee(x));
        return d->type == JSN_Identifier ||
               (d->type == JSN_MemberExpression && !jn_has(d, JS_FLAG_COMPUTED) &&
                jn_object(d)->type == JSN_Identifier && jn_property(d)->type == JSN_Identifier);
    }
    return false;
}
static bool m_decorated_target(JsNode *x, JsfKey k, void *ctx) {
    (void)ctx;
    return (x->type == JSN_VariableDeclarator && k == K_init) ||
           (x->type == JSN_ExportDefaultDeclaration && k == K_declaration) ||
           (x->type == JSN_TSExportAssignment && k == K_expression) ||
           (x->type == JSN_AssignmentExpression && k == K_right && jn_left(x)->type == JSN_MemberExpression &&
            jn_object(jn_left(x))->type == JSN_Identifier && sv_eq_cstr(jn_object(jn_left(x))->str, "module") &&
            jn_property(jn_left(x))->type == JSN_Identifier && sv_eq_cstr(jn_property(jn_left(x))->str, "exports"));
}
static bool m_decorated_decl(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type != JSN_VariableDeclaration ||
           (sv_eq_cstr(x->kind, "const") && jn_declarations(x).count == 1);
}

bool jsf_IsDecoratedFunction(const JsfPrinter *pr) {
    const JsfPathPredFn preds[] = {
        {m_decorated_arrow, NULL}, {m_decorated_call, NULL}, {m_decorated_target, NULL}, {m_decorated_decl, NULL}};
    return jsf_Match(pr, preds, 4);
}

static bool pred_before_close_paren(JsfComment *c, void *ctx) {
    JsfPrinter *pr = ctx;
    return jsf_GetNextNonSpaceNonCommentCharacter(pr, c->end) == ')';
}

JsfDoc *jsf_PrintFunctionParameters(JsfPrinter *pr, bool expand_arg, bool print_type_params) {
    JsNode *fn = jsf_node(pr);
    const JsNodeList *params = &jn_params(fn);
    JsfDoc *type_params = print_type_params ? jsf_PrintFunctionTypeParameters(pr) : NULL;
    if (params->count == 0) {
        JsfDoc *dangling = jsf_PrintDanglingComments(pr, false, pred_before_close_paren, pr, K_None);
        return CAT(type_params, S("("), dangling, S(")"));
    }
    const bool in_test_call = jsf_IsTestCall(pr, jsf_parent(pr), NULL);
    const bool hug = jsf_ShouldHugTheOnlyFunctionParameter(pr, fn);
    JsfParts printed = {0};
    const JsNodeList *list = jsf_ListOf(fn, K_params);
    for (uint32_t i = 0; list && i < list->count; i++) {
        jsf_push_at(pr, K_params, (int)i);
        PUSH(printed, jsf_Print(pr));
        if (i != params->count - 1) {
            PUSH(printed, S(","));
            if (in_test_call || hug) {
                PUSH(printed, S(" "));
            } else if (jsf_IsNextLineEmpty(pr, params->items[i])) {
                PUSH(printed, HARDLINE);
                PUSH(printed, HARDLINE);
            } else {
                PUSH(printed, LINE);
            }
        }
        jsf_pop(pr);
    }
    if (expand_arg && !jsf_IsDecoratedFunction(pr)) {
        if (WILL_BREAK(type_params) || WILL_BREAK(cat_parts(pr, &printed))) {
            pr->bailout = true;  // throw ArgExpansionBailout
            return NULL;
        }
        return GROUP(CAT(jdoc_remove_lines(pr->a, type_params), S("("),
                         jdoc_remove_lines(pr->a, cat_parts(pr, &printed)), S(")")));
    }
    bool has_not_decorator = true;
    for (uint32_t i = 0; i < params->count; i++) {
        if (jn_decorators(params->items[i]).count != 0) has_not_decorator = false;
    }
    if ((hug && has_not_decorator) || in_test_call) {
        JsfParts out = {0};
        PUSH(out, type_params);
        PUSH(out, S("("));
        jdoc_push_all(pr->a, &out, &printed);
        PUSH(out, S(")"));
        return cat_parts(pr, &out);
    }
    JsfParts inner = {0};
    PUSH(inner, SOFTLINE);
    jdoc_push_all(pr->a, &inner, &printed);
    return CAT(type_params, S("("), INDENT(cat_parts(pr, &inner)),
               IFBREAK(!jsf_HasRestParameter(fn) && pr->opts->trailing_comma_all ? S(",") : NULL, NULL), SOFTLINE,
               S(")"));
}

bool jsf_CanPrintParamsWithoutParens(JsfPrinter *pr, const JsNode *n) {
    const JsNodeList *ps = &jn_params(n);
    return ps->count == 1 && !jn_typeParameters(n) && !jsf_HasComment(pr, n, JSF_C_DANGLING, NULL, NULL) &&
           ps->items[0]->type == JSN_Identifier && !jn_typeAnnotation(ps->items[0]) &&
           !jsf_HasComment(pr, ps->items[0], 0, NULL, NULL) && !jn_has_ts(ps->items[0], JS_TS_OPTIONAL) &&
           !jn_returnType(n);
}

// ---------------------------------------------------------------- arrow-function.js

static bool pred_is_object_expression(const JsNode *x, void *ctx) {
    (void)ctx;
    return x->type == JSN_ObjectExpression;
}

bool jsf_ShouldAddParensIfNotBreak(const JsNode *n) {
    return n->type == JSN_ConditionalExpression &&
           !jsf_StartsWithNoLookaheadToken(n, pred_is_object_expression, NULL);
}

bool jsf_MayBreakAfterShortPrefix(JsfPrinter *pr, const JsNode *body, JsfDoc *body_doc) {
    (void)body_doc;
    return jsf_IsArrayExpression(body) || jsf_IsObjectExpression(body) || body->type == JSN_ArrowFunctionExpression ||
           body->type == JSN_BlockStatement || jsf_IsJsxElement(body) || jsf_IsTemplateOnItsOwnLine(pr, body);
}

static bool pred_before_arrow(JsfComment *c, void *ctx) {
    JsfPrinter *pr = ctx;
    const int64_t next = jsf_GetNextNonSpaceNonCommentCharacterIndex(pr, c->end);
    // text_.substr(next, 2) == "=>" (next is never past the end of the text)
    return next != JSF_NO_INDEX && sv_eq_cstr(sv_sub(pr->text, (size_t)next, 2), "=>");
}

JsfDoc *jsf_PrintArrowFunctionSignature(JsfPrinter *pr, const JsfArgs *a) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {0};
    if (jn_has(n, JS_FLAG_ASYNC)) PUSH(parts, S("async "));
    if (!pr->opts->arrow_parens_always && jsf_CanPrintParamsWithoutParens(pr, n)) {
        PUSH(parts, jsf_PrintAt(pr, K_params, 0));
    } else {
        const bool expand = a && (a->expand_last || a->expand_first);
        JsfDoc *return_type = jsf_PrintReturnType(pr);
        if (expand) {
            if (WILL_BREAK(return_type)) {
                pr->bailout = true;  // throw ArgExpansionBailout
                return NULL;
            }
            return_type = GROUP(jdoc_remove_lines(pr->a, return_type));
        }
        JsfDoc *params = jsf_PrintFunctionParameters(pr, expand, true);
        if (pr->bailout) return NULL;
        PUSH(parts, GROUP(CAT(params, return_type)));
    }
    JsfDoc *dangling = jsf_PrintDanglingComments(pr, false, pred_before_arrow, pr, K_None);
    if (dangling) {
        PUSH(parts, S(" "));
        PUSH(parts, dangling);
    }
    return cat_parts(pr, &parts);
}

typedef struct ArrowChainCtx {
    const JsfArgs *a;
    JsfParts signature_docs;
    JsfDoc *body_doc;
    JsfParts body_comments;
    bool should_break_chain;
    bool print_as_chain;
    JsNode *function_body;
} ArrowChainCtx;

// The recursion of printArrowFunction (rec). Returns at once with
// pr->bailout set (ArgExpansionBailout passing through).
static void arrow_chain_rec(JsfPrinter *pr, ArrowChainCtx *c) {
    JsNode *n = jsf_node(pr);
    JsfDoc *sig = jsf_PrintArrowFunctionSignature(pr, c->a);
    if (pr->bailout) return;
    if (c->signature_docs.len == 0) {
        PUSH(c->signature_docs, sig);
    } else {
        JsfSeparate s = jsf_PrintCommentsSeparately(pr);
        PUSH(c->signature_docs, CAT(s.leading, sig));
        // body_comments.insert(body_comments.begin(), s.trailing)
        PUSH(c->body_comments, NULL);
        memmove(c->body_comments.items + 1, c->body_comments.items,
                (c->body_comments.len - 1) * sizeof *c->body_comments.items);
        c->body_comments.items[0] = s.trailing;
    }
    if (c->print_as_chain) {
        if ((jn_returnType(n) && jn_params(n).count != 0) || jn_typeParameters(n)) c->should_break_chain = true;
        const JsNodeList *ps = &jn_params(n);
        for (uint32_t i = 0; i < ps->count; i++) {
            if (ps->items[i]->type != JSN_Identifier) c->should_break_chain = true;
        }
    }
    if (!c->print_as_chain || jn_body(n)->type != JSN_ArrowFunctionExpression) {
        c->body_doc = jsf_PrintArgs(pr, K_body, c->a);
        if (pr->bailout) return;
        c->function_body = jn_body(n);
    } else {
        jsf_push(pr, K_body);
        arrow_chain_rec(pr, c);
        jsf_pop(pr);
    }
}

JsfDoc *jsf_PrintArrowFunction(JsfPrinter *pr, const JsfArgs *args_in) {
    static const JsfArgs empty = {false, false, JSF_LAYOUT_NONE};
    const JsfArgs *a = args_in ? args_in : &empty;
    ArrowChainCtx c;
    memset(&c, 0, sizeof c);
    c.a = a;
    c.print_as_chain = !a->expand_last && jn_body(jsf_node(pr))->type == JSN_ArrowFunctionExpression;

    arrow_chain_rec(pr, &c);
    if (pr->bailout) return NULL;

    const bool print_as_chain = c.print_as_chain;
    const bool should_break_chain = c.should_break_chain;
    JsNode *function_body = c.function_body;
    JsfDoc *body_doc = c.body_doc;
    const bool body_same_line = !jsf_HasLeadingOwnLineComment(pr, function_body) &&
                                (function_body->type == JSN_SequenceExpression ||
                                 jsf_MayBreakAfterShortPrefix(pr, function_body, body_doc) ||
                                 (!should_break_chain && jsf_ShouldAddParensIfNotBreak(function_body)));
    JsNode *p = jsf_parent(pr);
    const bool is_callee = jsf_key(pr) == K_callee && jsf_IsCallLikeExpression(p);
    const JsfGroupId chain_id = jdoc_new_id(pr->a);

    // printArrowFunctionSignatures
    JsfDoc *signatures;
    if (c.signature_docs.len == 1) {
        signatures = c.signature_docs.items[0];
    } else if ((jsf_key(pr) != K_callee && jsf_IsCallLikeExpression(p)) || jsf_IsBinaryish(p)) {
        JsfParts rest = jdoc_parts_of(pr->a, c.signature_docs.items + 1, c.signature_docs.len - 1);
        signatures = GROUPB(CAT(c.signature_docs.items[0], S(" =>"),
                                INDENT(CAT(LINE, jdoc_join(pr->a, CAT(S(" =>"), LINE), &rest)))),
                            should_break_chain);
    } else if ((jsf_key(pr) == K_callee && jsf_IsCallLikeExpression(p)) || a->layout != JSF_LAYOUT_NONE) {
        signatures = GROUPB(jdoc_join(pr->a, CAT(S(" =>"), LINE), &c.signature_docs), should_break_chain);
    } else {
        signatures = GROUPB(INDENT(jdoc_join(pr->a, CAT(S(" =>"), LINE), &c.signature_docs)), should_break_chain);
    }

    bool should_break_signatures = false, should_indent_signatures = false, softline_in_indent = false;
    if (print_as_chain && (is_callee || a->layout != JSF_LAYOUT_NONE)) {
        should_indent_signatures = true;
        softline_in_indent = !jsf_HasComment(pr, jsf_node(pr), 0, NULL, NULL);
        should_break_signatures = a->layout == JSF_LAYOUT_CHAIN_TAIL_ARROW_CHAIN || (is_callee && !body_same_line);
    }

    // printArrowFunctionBody
    JsfDoc *trailing_comma = a->expand_last && pr->opts->trailing_comma_all ? IFBREAK(S(","), NULL) : NULL;
    JsfDoc *trailing_space =
        (a->expand_last || p->type == JSN_JSXExpressionContainer) && !jsf_HasComment(pr, jsf_node(pr), 0, NULL, NULL)
            ? SOFTLINE
            : NULL;
    JsfDoc *comments = cat_parts(pr, &c.body_comments);
    JsfDoc *body;
    if (body_same_line && jsf_ShouldAddParensIfNotBreak(function_body)) {
        body = CAT(S(" "),
                   GROUP(CAT(IFBREAK(NULL, S("(")), INDENT(CAT(SOFTLINE, body_doc)), IFBREAK(NULL, S(")")),
                             trailing_comma, trailing_space)),
                   comments);
    } else if (body_same_line) {
        body = CAT(S(" "), body_doc, comments);
    } else {
        body = CAT(INDENT(CAT(LINE, body_doc, comments)), trailing_comma, trailing_space);
    }

    return GROUP(CAT(jdoc_group(pr->a,
                                should_indent_signatures ? INDENT(CAT(softline_in_indent ? SOFTLINE : NULL, signatures))
                                                         : signatures,
                                should_break_signatures, chain_id),
                     S(" =>"), print_as_chain ? jdoc_indent_if_break(pr->a, body, chain_id, false) : GROUP(body),
                     print_as_chain && is_callee ? jdoc_if_break(pr->a, SOFTLINE, NULL, chain_id) : NULL));
}

// ---------------------------------------------------------------- object.js

static bool IsTsSignatureMember(const JsNode *n) {
    return n->type == JSN_TSPropertySignature || n->type == JSN_TSMethodSignature ||
           n->type == JSN_TSConstructSignatureDeclaration || n->type == JSN_TSCallSignatureDeclaration;
}

static bool m_import_type_options(JsNode *x, JsfKey k, void *ctx) {
    (void)ctx;
    return x->type == JSN_TSImportType && k == K_options;
}
static bool m_hug_param(JsNode *x, JsfKey k, void *ctx) {
    return k == K_params && jsf_ShouldHugTheOnlyFunctionParameter((JsfPrinter *)ctx, x);
}
static bool m_object_pattern_undecorated(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_ObjectPattern && jn_decorators(x).count == 0;
}
static bool m_key_type_annotation(JsNode *x, JsfKey k, void *ctx) {
    (void)x;
    (void)ctx;
    return k == K_typeAnnotation;
}
static bool m_object_pattern(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_ObjectPattern;
}
static bool m_assignment_or_declarator(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_AssignmentExpression || x->type == JSN_VariableDeclarator;
}

typedef struct ObjProp {
    JsNode *node;
    JsfDoc *printed;
} ObjProp;

JsfDoc *jsf_PrintObject(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const bool is_enum_body = n->type == JSN_TSEnumBody;
    const JsfKey field = n->type == JSN_TSTypeLiteral || is_enum_body ? K_members
                         : n->type == JSN_TSInterfaceBody            ? K_body
                                                                     : K_properties;
    ObjProp *props_loc = NULL;
    size_t nprops = 0;
    {
        const JsNodeList *list = jsf_ListOf(n, field);
        if (list && list->count) {
            props_loc = arena_alloc(&pr->a->mem, list->count * sizeof *props_loc);
            for (uint32_t i = 0; i < list->count; i++) {
                jsf_push_at(pr, field, (int)i);
                props_loc[nprops].node = jsf_node(pr);
                props_loc[nprops].printed = jsf_Print(pr);
                nprops++;
                jsf_pop(pr);
            }
        }
    }
    JsNode *p = jsf_parent(pr);
    bool any_nested_pattern = false;
    {
        const JsNodeList *ps = &jn_properties(n);
        for (uint32_t i = 0; i < ps->count; i++) {
            const JsNode *q = ps->items[i];
            if (q->type == JSN_Property && jn_value(q) &&
                (jn_value(q)->type == JSN_ObjectPattern || jn_value(q)->type == JSN_ArrayPattern)) {
                any_nested_pattern = true;
                break;
            }
        }
    }
    const bool should_break =
        n->type == JSN_TSInterfaceBody || is_enum_body ||
        (n->type == JSN_ObjectPattern && p->type != JSN_FunctionDeclaration && p->type != JSN_FunctionExpression &&
         p->type != JSN_ArrowFunctionExpression && p->type != JSN_AssignmentPattern && p->type != JSN_CatchClause &&
         any_nested_pattern) ||
        (n->type != JSN_ObjectPattern && nprops != 0 && jsf_HasNewlineInRange(pr, n->start, props_loc[0].node->start));

    JsfDoc *semi = pr->opts->semi ? S(";") : NULL;
    JsfDoc *separator =
        n->type == JSN_TSInterfaceBody || n->type == JSN_TSTypeLiteral ? IFBREAK(semi, S(";")) : S(",");
    JsfDoc *separator_parts[3];
    size_t nsep = 0;
    JsfParts props = {0};
    for (size_t i = 0; i < nprops; i++) {
        const ObjProp *q = &props_loc[i];
        JsfParts r = jdoc_parts_of(pr->a, separator_parts, nsep);
        PUSH(r, GROUP(q->printed));
        PUSH(props, cat_parts(pr, &r));
        separator_parts[0] = separator;
        separator_parts[1] = LINE;
        nsep = 2;
        if (IsTsSignatureMember(q->node) && jsf_HasComment(pr, q->node, JSF_C_PRETTIER_IGNORE, NULL, NULL)) {
            separator_parts[0] = separator_parts[1];
            nsep = 1;
        }
        if (jsf_IsNextLineEmpty(pr, q->node)) separator_parts[nsep++] = HARDLINE;
    }
    JsNode *last = nprops == 0 ? NULL : props_loc[nprops - 1].node;
    const JsfPathPredFn opt_preds[] = {{NULL, NULL}, {m_import_type_options, NULL}};
    const bool can_trailing =
        !(last && (last->type == JSN_RestElement ||
                   ((IsTsSignatureMember(last) || last->type == JSN_TSIndexSignature) &&
                    jsf_HasComment(pr, last, JSF_C_PRETTIER_IGNORE, NULL, NULL)))) &&
        !jsf_Match(pr, opt_preds, 2);

    JsfDoc *content;
    if (props.len == 0) {
        if (!jsf_HasComment(pr, n, JSF_C_DANGLING, NULL, NULL)) {
            JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
            return CAT(S("{"), S("}"), ta);
        }
        JsfDoc *dangling = jsf_PrintDanglingComments(pr, true, NULL, NULL, K_None);
        JsfDoc *optional = jsf_PrintOptionalToken(pr);
        JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
        content = GROUP(CAT(S("{"), dangling, SOFTLINE, S("}"), optional, ta));
    } else {
        JsfDoc *bl = pr->opts->bracket_spacing ? LINE : SOFTLINE;
        JsfParts inner = {0};
        PUSH(inner, bl);
        jdoc_push_all(pr->a, &inner, &props);
        JsfDoc *trailing = NULL;
        if (can_trailing) {
            const bool is_comma = !(n->type == JSN_TSInterfaceBody || n->type == JSN_TSTypeLiteral);
            // shouldPrintComma(options) is es5-level: true for "es5" and "all"
            trailing = is_comma ? S(",") : separator;
        }
        JsfDoc *optional = jsf_PrintOptionalToken(pr);
        JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
        content = CAT(S("{"), INDENT(cat_parts(pr, &inner)), IFBREAK(trailing, NULL), bl, S("}"), optional, ta);
    }

    const JsfPathPredFn hug1[] = {{m_object_pattern_undecorated, NULL}, {m_hug_param, pr}};
    const JsfPathPredFn hug2[] = {
        {NULL, NULL}, {m_key_type_annotation, NULL}, {m_key_type_annotation, NULL}, {m_hug_param, pr}};
    const JsfPathPredFn assign[] = {{m_object_pattern, NULL}, {m_assignment_or_declarator, NULL}};
    if (jsf_Match(pr, hug1, 2) || (jsf_IsObjectType(n) && jsf_Match(pr, hug2, 4)) ||
        (!should_break && jsf_Match(pr, assign, 2))) {
        return content;
    }
    return GROUPB(content, should_break);
}

// ---------------------------------------------------------------- array.js

JsfDoc *jsf_PrintArrayElements(JsfPrinter *pr) {
    JsfParts parts = {0};
    const JsNodeList *list = jsf_ListOf(jsf_node(pr), K_elements);
    for (uint32_t i = 0; list && i < list->count; i++) {
        jsf_push_at(pr, K_elements, (int)i);
        JsNode *e = jsf_node(pr);
        PUSH(parts, e ? GROUP(jsf_Print(pr)) : NULL);
        if (!jsf_IsLast(pr)) {
            PUSH(parts, CAT(S(","), LINE, e && jsf_IsLineAfterElementEmpty(pr, e) ? SOFTLINE : NULL));
        }
        jsf_pop(pr);
    }
    return cat_parts(pr, &parts);
}

JsfDoc *jsf_PrintArrayElementsConcisely(JsfPrinter *pr, JsfDoc *trailing_comma) {
    JsfParts parts = {0};
    const JsNodeList *list = jsf_ListOf(jsf_node(pr), K_elements);
    for (uint32_t i = 0; list && i < list->count; i++) {
        jsf_push_at(pr, K_elements, (int)i);
        JsNode *e = jsf_node(pr);
        const bool last = jsf_IsLast(pr);
        JsfDoc *d = jsf_Print(pr);
        PUSH(parts, CAT(d, last ? trailing_comma : S(",")));
        if (!last) {
            PUSH(parts, jsf_IsLineAfterElementEmpty(pr, e) ? CAT(HARDLINE, HARDLINE)
                        : jsf_HasComment(pr, jsf_Next(pr), JSF_C_LEADING | JSF_C_LINE, NULL, NULL) ? HARDLINE
                                                                                                  : LINE);
        }
        jsf_pop(pr);
    }
    return jdoc_fill(pr->a, &parts);
}

JsfDoc *jsf_PrintArray(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const JsNodeList *elements = &jn_elements(n);
    if (elements->count == 0) {
        if (!jsf_HasComment(pr, n, JSF_C_DANGLING, NULL, NULL)) {
            JsfDoc *optional = jsf_PrintOptionalToken(pr);
            JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
            return CAT(S("[]"), optional, ta);
        }
        JsfDoc *dangling = jsf_PrintDanglingComments(pr, true, NULL, NULL, K_None);
        JsfDoc *optional = jsf_PrintOptionalToken(pr);
        JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
        return CAT(GROUP(CAT(S("["), dangling, SOFTLINE, S("]"))), optional, ta);
    }
    JsNode *last = elements->items[elements->count - 1];
    const bool can_trailing = !jsf_Is(last, JSN_RestElement);
    const bool forced_trailing = last == NULL;
    const JsfGroupId id = jdoc_new_id(pr->a);
    bool should_break = !pr->in_jest_each && elements->count > 1;
    if (should_break) {
        for (size_t i = 0; i < elements->count; i++) {
            JsNode *e = elements->items[i];
            if (!jsf_IsArrayExpression(e) && !jsf_IsObjectExpression(e)) {
                should_break = false;
                break;
            }
            JsNode *next = i + 1 < elements->count ? elements->items[i + 1] : NULL;
            if (next && e->type != next->type) {
                should_break = false;
                break;
            }
            // An object's properties are kept where an array's elements are.
            const size_t count = jn_elements(e).count;
            if (count <= 1) {
                should_break = false;
                break;
            }
        }
    }
    const bool concise = jsf_IsConciselyPrintedArray(pr, n);
    JsfDoc *trailing_comma = !can_trailing     ? NULL
                             : forced_trailing ? S(",")
                             : concise         ? jdoc_if_break(pr->a, S(","), NULL, id)
                                               : IFBREAK(S(","), NULL);
    JsfDoc *body;
    if (concise) {
        body = jsf_PrintArrayElementsConcisely(pr, trailing_comma);
    } else {
        JsfDoc *els = jsf_PrintArrayElements(pr);
        body = CAT(els, trailing_comma);
    }
    JsfDoc *dangling = jsf_PrintDanglingComments(pr, false, NULL, NULL, K_None);
    JsfDoc *optional = jsf_PrintOptionalToken(pr);
    JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
    return CAT(jdoc_group(pr->a, CAT(S("["), INDENT(CAT(SOFTLINE, body, dangling)), SOFTLINE, S("]")), should_break, id),
               optional, ta);
}

// ---------------------------------------------------------------- template-literal.js

static int GetAlignmentSize(StrView text, int tab_width) {
    if (tab_width == 0) tab_width = 1;  // HEAD divided by zero (indent 0); a 0 tab width counts as 1
    int size = 0;
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\t') {
            size = size + tab_width - (size % tab_width);
        } else {
            size++;
        }
    }
    return size;
}

static int GetIndentSize(StrView value, int tab_width) {
    const size_t nl = sv_rfind_char(value, '\n');
    if (nl == SV_NPOS) return 0;
    StrView rest = sv_tail(value, nl + 1);
    size_t k = 0;
    while (k < rest.len && (rest.ptr[k] == ' ' || rest.ptr[k] == '\t')) k++;
    return GetAlignmentSize(sv_sub(rest, 0, k), tab_width);
}

static bool jest_trigger(StrView name) {
    if (name.len != 0 && (name.ptr[0] == 'f' || name.ptr[0] == 'x')) {
        const StrView rest = sv_tail(name, 1);
        if (sv_eq_cstr(rest, "describe") || sv_eq_cstr(rest, "it") || sv_eq_cstr(rest, "test")) return true;
    }
    return sv_eq_cstr(name, "describe") || sv_eq_cstr(name, "it") || sv_eq_cstr(name, "test");
}

bool jsf_IsJestEachTemplateLiteral(JsfPrinter *pr) {
    JsNode *p = jsf_parent(pr);
    if (!jsf_Is(p, JSN_TaggedTemplateExpression) || jn_quasi(p) != jsf_node(pr)) return false;
    const JsNode *tag = jn_tag(p);
    if (!jsf_Is(tag, JSN_MemberExpression) || jn_has(tag, JS_FLAG_COMPUTED) ||
        !jsf_Is(jn_property(tag), JSN_Identifier) || !sv_eq_cstr(jn_property(tag)->str, "each")) {
        return false;
    }
    const JsNode *o = jn_object(tag);
    if (jsf_Is(o, JSN_Identifier)) return jest_trigger(o->str);
    return jsf_Is(o, JSN_MemberExpression) && !jn_has(o, JS_FLAG_COMPUTED) && jsf_Is(jn_property(o), JSN_Identifier) &&
           (sv_eq_cstr(jn_property(o)->str, "only") || sv_eq_cstr(jn_property(o)->str, "skip")) &&
           jsf_Is(jn_object(o), JSN_Identifier) && jest_trigger(jn_object(o)->str);
}

// A list of strings (std::vector<std::string_view>), in the doc arena.
typedef struct SvList {
    StrView *items;
    size_t len, cap;
} SvList;

static void svl_push(JsfPrinter *pr, SvList *v, StrView s) {
    if (v->len == v->cap) {
        const size_t cap = v->cap ? v->cap * 2 : 8;
        StrView *items = arena_alloc(&pr->a->mem, cap * sizeof *items);
        if (v->len) memcpy(items, v->items, v->len * sizeof *items);
        v->items = items;
        v->cap = cap;
    }
    v->items[v->len++] = s;
}

static SvList SplitHeader(JsfPrinter *pr, StrView s) {
    // trim().split(/\s*\|\s*/)
    s = jsf_TrimJs(s);
    SvList out = {0};
    size_t start = 0;
    while (true) {
        const size_t bar = sv_find_char(s, '|', start);
        StrView part = sv_sub(s, start, bar == SV_NPOS ? SV_NPOS : bar - start);
        svl_push(pr, &out, jsf_TrimJs(part));
        if (bar == SV_NPOS) break;
        start = bar + 1;
    }
    return out;
}

// printDocToString(doc, {printWidth: Infinity, tabWidth, useTabs}) into `out`.
static void print_doc_unbounded(JsfPrinter *pr, JsfDoc *d, Str *out) {
    JsfPrintOptions po;
    jdoc_print_options_init(&po);
    po.width = -1;
    po.tab_width = pr->opts->indent;
    po.use_tabs = pr->opts->use_tabs;
    (void)jdoc_print_doc_to_string(pr->a, d, &po, out);  // no work budget: never fails
}

typedef struct JestRow {
    bool has_line_break;
    const StrView *cells;
    size_t n;
} JestRow;

JsfDoc *jsf_PrintJestEachTemplateLiteral(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    const SvList header = SplitHeader(pr, jsf_Raw(jn_quasis(n).items[0]));
    bool any = header.len > 1;
    for (size_t k = 0; k < header.len; k++) {
        if (header.items[k].len != 0) any = true;
    }
    if (!any) return NULL;
    pr->in_jest_each = true;
    JsfParts expressions = jsf_PrintAll(pr, K_expressions);
    // catch (...) { in_jest_each_ = false; throw; }
    pr->in_jest_each = false;
    if (pr->bailout) return NULL;
    StrView *cells_text = arena_alloc(&pr->a->mem, (expressions.len ? expressions.len : 1) * sizeof *cells_text);
    for (size_t k = 0; k < expressions.len; k++) {
        Str s = STR_INIT;
        print_doc_unbounded(pr, expressions.items[k], &s);
        cells_text[k] = jsf_cat(pr, 3, SV_LIT("${"), str_view(&s), SV_LIT("}"));
        str_free(&s);
    }
    // body rows: runs of cells_text (one row per line of the table).
    const uint32_t nquasis = jn_quasis(n).count;
    JestRow *body = arena_alloc(&pr->a->mem, (nquasis + 1) * sizeof *body);
    size_t nbody = 1;
    body[0].has_line_break = false;
    body[0].cells = cells_text;
    body[0].n = 0;
    for (size_t i = 1; i < nquasis; i++) {
        JestRow *row = &body[nbody - 1];
        const StrView cell = cells_text[i - 1];
        row->n++;  // row.cells.push_back(cell): the cells of a row are consecutive
        if (sv_find_char(cell, '\n', 0) != SV_NPOS) row->has_line_break = true;
        if (sv_find_char(jsf_Raw(jn_quasis(n).items[i]), '\n', 0) != SV_NPOS) {
            body[nbody].has_line_break = false;
            body[nbody].cells = cells_text + i;
            body[nbody].n = 0;
            nbody++;
        }
    }
    size_t max_cols = header.len;
    for (size_t r = 0; r < nbody; r++) {
        if (body[r].n > max_cols) max_cols = body[r].n;
    }
    int *widths = arena_calloc(&pr->a->mem, max_cols ? max_cols : 1, sizeof *widths);
    JestRow *table = arena_alloc(&pr->a->mem, (nbody + 1) * sizeof *table);
    size_t ntable = 0;
    table[ntable].has_line_break = false;
    table[ntable].cells = header.items;
    table[ntable].n = header.len;
    ntable++;
    for (size_t r = 0; r < nbody; r++) {
        if (body[r].n != 0) table[ntable++] = body[r];
    }
    for (size_t r = 0; r < ntable; r++) {
        if (table[r].has_line_break) continue;
        for (size_t k = 0; k < table[r].n; k++) {
            const int w = jdoc_string_width(table[r].cells[k]);
            if (w > widths[k]) widths[k] = w;
        }
    }
    JsfParts rows = {0};
    for (size_t r = 0; r < ntable; r++) {
        JsfParts cells = {0};
        for (size_t k = 0; k < table[r].n; k++) {
            const StrView cell = table[r].cells[k];
            size_t pad = 0;
            if (!table[r].has_line_break) pad = (size_t)(widths[k] - jdoc_string_width(cell));
            char *buf = arena_alloc(&pr->a->mem, cell.len + pad + 1);
            if (cell.len) memcpy(buf, cell.ptr, cell.len);
            memset(buf + cell.len, ' ', pad);
            buf[cell.len + pad] = '\0';
            PUSH(cells, jdoc_str(pr->a, sv_make(buf, cell.len + pad)));  // a_.Own(c): "" -> nullptr
        }
        PUSH(rows, jdoc_join(pr->a, S(" | "), &cells));
    }
    return CAT(pr->a->line_suffix_boundary, S("`"), INDENT(CAT(HARDLINE, jdoc_join(pr->a, HARDLINE, &rows))), HARDLINE,
               S("`"));
}

JsfDoc *jsf_PrintTemplateLiteral(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (n->type == JSN_TemplateLiteral && jsf_IsJestEachTemplateLiteral(pr)) {
        JsfDoc *d = jsf_PrintJestEachTemplateLiteral(pr);
        if (pr->bailout) return NULL;
        if (d) return d;
    }
    JsfParts expression_docs = jsf_PrintAll(pr, K_expressions);
    JsfParts parts = {0};
    PUSH(parts, pr->a->line_suffix_boundary);
    PUSH(parts, S("`"));
    int previous_indent = 0;
    const JsNodeList *quasis = jsf_ListOf(n, K_quasis);
    for (uint32_t qi = 0; quasis && qi < quasis->count; qi++) {
        const size_t index = qi;
        jsf_push_at(pr, K_quasis, (int)qi);
        JsNode *quasi = jsf_node(pr);
        PUSH(parts, jsf_Print(pr));
        if (jn_has(quasi, JS_FLAG_TAIL)) {
            jsf_pop(pr);
            continue;
        }
        const StrView text = jsf_Raw(quasi);
        const int indent_size =
            sv_find_char(text, '\n', 0) != SV_NPOS ? GetIndentSize(text, pr->opts->indent) : previous_indent;
        previous_indent = indent_size;
        JsfDoc *expr_doc = expression_docs.items[index];
        JsNode *expr = jn_expressions(n).items[index];
        bool has_newline = jsf_HasNewlineInRange(pr, quasi->end, jn_quasis(n).items[index + 1]->start);
        if (!has_newline) {
            Str rendered = STR_INIT;
            print_doc_unbounded(pr, expr_doc, &rendered);
            if (sv_find_char(str_view(&rendered), '\n', 0) != SV_NPOS) {
                has_newline = true;
            } else {
                expr_doc = jdoc_own(pr->a, str_view(&rendered));
            }
            str_free(&rendered);
        }
        if (has_newline && (jsf_HasComment(pr, expr, 0, NULL, NULL) || expr->type == JSN_Identifier ||
                            jsf_IsMemberExpression(expr) || expr->type == JSN_ConditionalExpression ||
                            expr->type == JSN_SequenceExpression || jsf_IsBinaryCastExpression(expr) ||
                            jsf_IsBinaryish(expr))) {
            expr_doc = CAT(INDENT(CAT(SOFTLINE, expr_doc)), SOFTLINE);
        }
        JsfDoc *aligned = indent_size == 0 && text.len != 0 && text.ptr[text.len - 1] == '\n'
                              ? jdoc_dedent_to_root(pr->a, expr_doc)
                              : jdoc_add_alignment_to_doc(pr->a, expr_doc, indent_size, pr->opts->indent);
        PUSH(parts, GROUP(CAT(S("${"), aligned, pr->a->line_suffix_boundary, S("}"))));
        jsf_pop(pr);
    }
    PUSH(parts, S("`"));
    return cat_parts(pr, &parts);
}

JsfDoc *jsf_PrintTaggedTemplateLiteral(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *quasi = jsf_PrintKey(pr, K_quasi);
    JsfDoc *space = NULL;
    const JsfComments leading = jsf_GetComments(pr, jn_quasi(n), JSF_C_LEADING, NULL, NULL);
    if (leading.len != 0) {
        const JsNode *before = jn_typeArguments(n) ? jn_typeArguments(n) : jn_tag(n);
        space = jsf_HasNewlineInRange(pr, before->end, leading.items[0]->start) ? SOFTLINE : S(" ");
    }
    JsfDoc *tag = jsf_PrintKey(pr, K_tag);
    JsfDoc *type_args = jsf_PrintKey(pr, K_typeArguments);
    return CAT(tag, type_args, space, pr->a->line_suffix_boundary, quasi);
}
