// Prettier 3.6.2's TypeScript printers: language-js/print/{typescript,
// type-annotation,type-parameters,interface,enum,mapped-type,
// cast-expression,decorators}.js, over js_parse's typescript-estree trees.
//
// Evaluation order: as in js_format_expr.c, every call with an effect on
// the printer is made in its own statement in the C++ (left-to-right) order;
// CAT() only sees docs already made and pure builders.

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
#define PUSH(p, d) jdoc_push(pr->a, &(p), (d))

static JsfDoc *cat_parts(JsfPrinter *pr, const JsfParts *p) { return jdoc_cat_parts(pr->a, p); }

// ---------------------------------------------------------------- utils/index.js (types)

bool jsf_IsTsKeywordType(const JsNode *n) {
    if (!n) return false;
    switch (n->type) {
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
            return true;
        default:
            return false;
    }
}

bool jsf_IsSimpleType(const JsNode *n) {
    if (!n) return false;
    if (jsf_IsTsKeywordType(n)) return true;
    switch (n->type) {
        case JSN_TSThisType:
        case JSN_TSLiteralType:
        case JSN_TSTemplateLiteralType:
            return true;
        case JSN_TSTypeReference:
            return !jn_typeArguments(n);
        default:
            return false;
    }
}

bool jsf_IsObjectType(const JsNode *n) { return n && (n->type == JSN_TSTypeLiteral || n->type == JSN_TSMappedType); }
bool jsf_IsUnionType(const JsNode *n) { return n && n->type == JSN_TSUnionType; }
bool jsf_IsBinaryCastExpression(const JsNode *n) {
    return n && (n->type == JSN_TSAsExpression || n->type == JSN_TSSatisfiesExpression);
}

// type-annotation.js shouldHugType
bool jsf_ShouldHugType(JsfPrinter *pr, const JsNode *n) {
    if (jsf_IsSimpleType(n) || jsf_IsObjectType(n)) return true;
    if (!jsf_IsUnionType(n)) return false;
    // shouldHugUnionType
    const JsNode *object_type = NULL;
    const JsNodeList *types = &jn_types(n);
    for (uint32_t i = 0; i < types->count; i++) {
        if (jsf_HasComment(pr, types->items[i], 0, NULL, NULL)) return false;
    }
    for (uint32_t i = 0; i < types->count; i++) {
        const JsNode *t = types->items[i];
        if (t->type == JSN_TSTypeLiteral || t->type == JSN_TSTypeReference) {
            object_type = t;
            break;
        }
    }
    if (!object_type) return false;
    for (uint32_t i = 0; i < types->count; i++) {
        const JsNode *t = types->items[i];
        if (t != object_type && t->type != JSN_TSVoidKeyword && t->type != JSN_TSNullKeyword) return false;
    }
    return true;
}

// ---------------------------------------------------------------- type-annotation.js

static bool m_is_ts_type_annotation(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_TSTypeAnnotation;
}
static bool m_fn_type_return(JsNode *x, JsfKey k, void *ctx) {
    (void)ctx;
    return (k == K_returnType || k == K_typeAnnotation) &&
           (x->type == JSN_TSFunctionType || x->type == JSN_TSConstructorType);
}
static bool m_type_predicate_annotation(JsNode *x, JsfKey k, void *ctx) {
    (void)ctx;
    return k == K_typeAnnotation && x->type == JSN_TSTypePredicate;
}

StrView jsf_TypeAnnotationFirstToken(JsfPrinter *pr) {
    const JsfPathPredFn arrow[] = {{m_is_ts_type_annotation, NULL}, {m_fn_type_return, NULL}};
    if (jsf_Match(pr, arrow, 2)) return SV_LIT("=>");
    const JsfPathPredFn pred[] = {{m_is_ts_type_annotation, NULL}, {m_type_predicate_annotation, NULL}};
    if (jsf_Match(pr, pred, 2)) return SV_LIT("");
    return SV_LIT(":");
}

JsfDoc *jsf_PrintTypeAnnotationProperty(JsfPrinter *pr, JsfKey k) {
    JsNode *ta = jsf_Child(jsf_node(pr), k);
    if (!ta) return NULL;
    bool space = false;
    if (ta->type == JSN_TSTypeAnnotation) {
        jsf_push(pr, k);
        const StrView first = jsf_TypeAnnotationFirstToken(pr);
        jsf_pop(pr);
        if (sv_eq_cstr(first, "=>") ||
            (sv_eq_cstr(first, ":") && jsf_HasComment(pr, ta, JSF_C_LEADING, NULL, NULL))) {
            space = true;
        }
    }
    JsfDoc *d = jsf_PrintKey(pr, k);
    return space ? CAT(S(" "), d) : d;
}

JsfDoc *jsf_PrintTypeAnnotation(JsfPrinter *pr) {
    const StrView token = jsf_TypeAnnotationFirstToken(pr);
    if (token.len == 0) return jsf_PrintKey(pr, K_typeAnnotation);
    JsfDoc *d = jsf_PrintKey(pr, K_typeAnnotation);
    return CAT(SV(token), S(" "), d);
}

JsfDoc *jsf_PrintTypeAlias(JsfPrinter *pr) {
    JsfDoc *declare = jsf_PrintDeclareToken(pr);
    JsfDoc *id = jsf_PrintKey(pr, K_id);
    JsfDoc *type_params = jsf_PrintKey(pr, K_typeParameters);
    JsfDoc *assignment = jsf_PrintAssignment(pr, CAT(declare, S("type "), id, type_params), S(" ="), K_typeAnnotation);
    return CAT(assignment, pr->opts->semi ? S(";") : NULL);
}

JsfDoc *jsf_PrintIntersectionType(JsfPrinter *pr) {
    bool was_indented = false;
    JsfParts out = {0};
    const JsNodeList *types = &jn_types(jsf_node(pr));
    const JsNodeList *list = jsf_ListOf(jsf_node(pr), K_types);
    for (uint32_t i = 0; list && i < list->count; i++) {
        const int index = (int)i;
        jsf_push_at(pr, K_types, index);
        JsfDoc *doc = jsf_Print(pr);
        if (index == 0) {
            PUSH(out, doc);
            jsf_pop(pr);
            continue;
        }
        JsNode *cur = jsf_node(pr);
        JsNode *prev = types->items[(size_t)index - 1];
        const bool cur_obj = jsf_IsObjectType(cur);
        const bool prev_obj = jsf_IsObjectType(prev);
        if (prev_obj && cur_obj) {
            PUSH(out, CAT(S(" & "), was_indented ? INDENT(doc) : doc));
        } else if ((!prev_obj && !cur_obj) || jsf_HasLeadingOwnLineComment(pr, cur)) {
            PUSH(out, INDENT(CAT(S(" &"), LINE, doc)));
        } else {
            if (index > 1) was_indented = true;
            PUSH(out, CAT(S(" & "), index > 1 ? INDENT(doc) : doc));
        }
        jsf_pop(pr);
    }
    return GROUP(cat_parts(pr, &out));
}

JsfDoc *jsf_PrintUnionType(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsNode *p = jsf_parent(pr);
    const bool should_indent =
        p->type != JSN_TSTypeParameterInstantiation && p->type != JSN_TSTypeReference &&
        p->type != JSN_TSTypeAssertion && p->type != JSN_TSTupleType &&
        !((p->type == JSN_VariableDeclarator || p->type == JSN_TSTypeAliasDeclaration) &&
          jsf_HasLeadingOwnLineComment(pr, n));
    const bool should_hug = jsf_ShouldHugType(pr, n);
    JsfParts printed = {0};
    const JsNodeList *list = jsf_ListOf(n, K_types);
    for (uint32_t i = 0; list && i < list->count; i++) {
        jsf_push_at(pr, K_types, (int)i);
        JsfDoc *d = jsf_Print(pr);
        if (!should_hug) d = jdoc_align(pr->a, 2, d);
        PUSH(printed, jsf_PrintComments(pr, d));
        jsf_pop(pr);
    }
    if (should_hug) return jdoc_join(pr->a, S(" | "), &printed);
    const bool should_add_start_line = should_indent && !jsf_HasLeadingOwnLineComment(pr, n);
    JsfDoc *code = CAT(IFBREAK(CAT(should_add_start_line ? LINE : NULL, S("| ")), NULL),
                       jdoc_join(pr->a, CAT(LINE, S("| ")), &printed));
    if (jsf_NeedsParens(pr)) return GROUP(CAT(INDENT(code), SOFTLINE));
    if (p->type == JSN_TSTupleType && jn_elementTypes(p).count > 1) {
        return GROUP(
            CAT(INDENT(CAT(IFBREAK(CAT(S("("), SOFTLINE), NULL), code)), SOFTLINE, IFBREAK(S(")"), NULL)));
    }
    return GROUP(should_indent ? INDENT(code) : code);
}

JsfDoc *jsf_PrintFunctionType(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {0};
    PUSH(parts, jsf_PrintAbstractToken(pr));
    if (n->type == JSN_TSConstructorType || n->type == JSN_TSConstructSignatureDeclaration) PUSH(parts, S("new "));
    JsfDoc *params = jsf_PrintFunctionParameters(pr, false, true);
    JsfDoc *return_type = jsf_PrintTypeAnnotationProperty(pr, jn_returnType(n) ? K_returnType : K_typeAnnotation);
    if (jsf_ShouldGroupFunctionParameters(pr, n, return_type)) params = GROUP(params);
    PUSH(parts, params);
    PUSH(parts, return_type);
    return GROUP(cat_parts(pr, &parts));
}

JsfDoc *jsf_PrintTypePredicate(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfDoc *name = jsf_PrintKey(pr, K_parameterName);
    JsfDoc *ta = NULL;
    if (jn_typeAnnotation(n)) {
        JsfDoc *t = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
        ta = CAT(S(" is "), t);
    }
    return CAT(jn_has_ts(n, JS_TS_ASSERTS) ? S("asserts ") : NULL, name, ta);
}

// ---------------------------------------------------------------- type-parameters.js

JsfDoc *jsf_PrintDanglingCommentsForInline(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (!jsf_HasComment(pr, n, JSF_C_DANGLING, NULL, NULL)) return NULL;
    const bool only_block = !jsf_HasComment(pr, n, JSF_C_LINE, NULL, NULL);
    JsfDoc *printed = jsf_PrintDanglingComments(pr, !only_block, NULL, NULL, K_None);
    if (only_block) return printed;
    return CAT(printed, HARDLINE);
}

static bool m_not_single_object_param(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    const JsfKey params_key = *(const JsfKey *)ctx;
    const JsNodeList *ps = jsf_ListOf(x, params_key);
    return !(ps && ps->count == 1 && jsf_IsObjectType(ps->items[0]));
}
static bool m_key_type_annotation(JsNode *x, JsfKey k, void *ctx) {
    (void)x;
    (void)ctx;
    return k == K_typeAnnotation;
}
static bool m_is_identifier(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_Identifier;
}
static bool m_arrow_function_variable(JsNode *x, JsfKey k, void *ctx) {
    (void)k;
    (void)ctx;
    return x->type == JSN_VariableDeclarator && jsf_Is(jn_init(x), JSN_ArrowFunctionExpression);
}

JsfDoc *jsf_PrintTypeParameters(JsfPrinter *pr, JsfKey params_key) {
    JsNode *n = jsf_node(pr);
    const JsNodeList *params = jsf_ListOf(n, params_key);
    if (!params) return jsf_PrintKey(pr, params_key);
    const bool in_test_call = jsf_IsTestCall(pr, jsf_grandparent(pr), NULL);
    // isArrowFunctionVariable: path.match(not one object-type param, _, key typeAnnotation, Identifier,
    // isArrowFunctionVariableDeclarator)
    JsfKey key_ctx = params_key;
    const JsfPathPredFn preds[] = {{m_not_single_object_param, &key_ctx},
                                   {NULL, NULL},
                                   {m_key_type_annotation, NULL},
                                   {m_is_identifier, NULL},
                                   {m_arrow_function_variable, NULL}};
    const bool arrow_var = jsf_Match(pr, preds, 5);
    const bool should_inline =
        params->count == 0 ||
        (!arrow_var && (in_test_call || (params->count == 1 && jsf_ShouldHugType(pr, params->items[0]))));
    if (should_inline) {
        JsfParts all = jsf_PrintAll(pr, params_key);
        JsfDoc *joined = jdoc_join(pr->a, S(", "), &all);
        JsfDoc *dangling = jsf_PrintDanglingCommentsForInline(pr);
        return CAT(S("<"), joined, dangling, S(">"));
    }
    JsfDoc *trailing_comma;
    if (n->type == JSN_TSTypeParameterInstantiation) {
        trailing_comma = NULL;
    } else if (params->count == 1 && !jn_constraint(params->items[0]) &&
               jsf_parent(pr)->type == JSN_ArrowFunctionExpression &&
               !(pr->opts->typescript && !pr->opts->jsx)) {
        // shouldForceTrailingComma: not a .ts file (.tsx keeps `<T,>`)
        trailing_comma = S(",");
    } else {
        trailing_comma = IFBREAK(S(","), NULL);
    }
    JsfParts all = jsf_PrintAll(pr, params_key);
    JsfDoc *contents =
        CAT(S("<"), INDENT(CAT(SOFTLINE, jdoc_join(pr->a, CAT(S(","), LINE), &all))), trailing_comma, SOFTLINE, S(">"));
    return jdoc_group(pr->a, contents, false, jsf_TypeParametersGroupId(pr, n));
}

JsfDoc *jsf_PrintTypeParameter(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {0};
    PUSH(parts, jn_has_ts(n, JS_TS_CONST) ? S("const ") : NULL);
    if (jn_has_ts(n, JS_TS_IN)) PUSH(parts, S("in "));
    if (jn_has_ts(n, JS_TS_OUT)) PUSH(parts, S("out "));
    PUSH(parts, jsf_PrintKey(pr, K_name));
    if (jn_constraint(n)) {
        const JsfGroupId id = jdoc_new_id(pr->a);
        PUSH(parts, S(" extends"));
        PUSH(parts, jdoc_group(pr->a, INDENT(LINE), false, id));
        PUSH(parts, pr->a->line_suffix_boundary);
        PUSH(parts, jdoc_indent_if_break(pr->a, jsf_PrintKey(pr, K_constraint), id, false));
    }
    if (jn_defaultType(n)) {
        PUSH(parts, S(" = "));
        PUSH(parts, jsf_PrintKey(pr, K_defaultType));
    }
    return GROUP(cat_parts(pr, &parts));
}

// ---------------------------------------------------------------- interface.js

JsfDoc *jsf_PrintInterface(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts parts = {0};
    PUSH(parts, jsf_PrintDeclareToken(pr));
    PUSH(parts, S("interface"));
    JsfParts parts_group = {0}, extends_parts = {0};
    PUSH(parts_group, S(" "));
    PUSH(parts_group, jsf_PrintKey(pr, K_id));
    PUSH(parts_group, jsf_PrintKey(pr, K_typeParameters));
    const bool indent_only_heritage =
        jn_typeParameters(n) && !jsf_HasComment(pr, jn_typeParameters(n), JSF_C_TRAILING | JSF_C_LINE, NULL, NULL);
    const JsNodeList *ext = &jn_extends_list(n);
    if (ext->count != 0) {
        JsfParts all = jsf_PrintAll(pr, K_extends_);
        JsfDoc *joined = jdoc_join(pr->a, CAT(S(","), LINE), &all);
        PUSH(extends_parts, indent_only_heritage
                                ? jdoc_if_break(pr->a, S(" "), LINE, jsf_TypeParametersGroupId(pr, jn_typeParameters(n)))
                                : LINE);
        PUSH(extends_parts, S("extends "));
        PUSH(extends_parts, ext->count == 1 ? joined : INDENT(joined));
    }
    if (jsf_HasComment(pr, jn_id(n), JSF_C_TRAILING, NULL, NULL) || ext->count != 0) {
        if (indent_only_heritage) {
            JsfParts g = jdoc_parts_of(pr->a, parts_group.items, parts_group.len);
            PUSH(g, INDENT(cat_parts(pr, &extends_parts)));
            PUSH(parts, GROUP(cat_parts(pr, &g)));
        } else {
            JsfParts g = jdoc_parts_of(pr->a, parts_group.items, parts_group.len);
            jdoc_push_all(pr->a, &g, &extends_parts);
            PUSH(parts, GROUP(INDENT(cat_parts(pr, &g))));
        }
    } else {
        jdoc_push_all(pr->a, &parts, &parts_group);
        jdoc_push_all(pr->a, &parts, &extends_parts);
    }
    PUSH(parts, S(" "));
    PUSH(parts, jsf_PrintKey(pr, K_body));
    return GROUP(cat_parts(pr, &parts));
}

// ---------------------------------------------------------------- mapped-type.js

static JsfDoc *mapped_modifier(JsfPrinter *pr, const JsNode *n, uint32_t plus, uint32_t minus, const char *keyword) {
    if (jn_has_ts(n, plus)) return CAT(S("+"), jsf_S(pr, keyword));
    if (jn_has_ts(n, minus)) return CAT(S("-"), jsf_S(pr, keyword));
    return jsf_S(pr, keyword);
}

JsfDoc *jsf_PrintMappedType(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    // objectWrap "preserve": break after `{` when the source does.
    bool should_break = false;
    if (jn_key(n)) {
        const uint32_t start = n->start;
        const StrView after = jsf_GetTextWithoutComments(pr, start + 1, jn_key(n)->start);
        size_t k = 0;
        while (k < after.len && (after.ptr[k] == ' ' || after.ptr[k] == '\t' || after.ptr[k] == '\n' ||
                                 after.ptr[k] == '\r' || after.ptr[k] == '\v' || after.ptr[k] == '\f')) {
            k++;
        }
        const int64_t next_token =
            k < after.len ? (int64_t)start + 1 + (int64_t)k : (int64_t)start;  // search() = -1
        if (jsf_HasNewlineInRange(pr, start, next_token)) should_break = true;
    }
    JsfDoc *bl = pr->opts->bracket_spacing ? LINE : SOFTLINE;
    JsfDoc *readonly =
        jn_has_ts(n, JS_TS_READONLY)
            ? CAT(mapped_modifier(pr, n, JS_TS_READONLY_PLUS, JS_TS_READONLY_MINUS, "readonly"), S(" "))
            : NULL;
    JsfDoc *key = jsf_PrintKey(pr, K_key);
    JsfDoc *constraint = jsf_PrintKey(pr, K_constraint);
    JsfDoc *name_type = NULL;
    if (jn_nameType(n)) {
        JsfDoc *nt = jsf_PrintKey(pr, K_nameType);
        name_type = CAT(S(" as "), nt);
    }
    JsfDoc *optional =
        jn_has_ts(n, JS_TS_OPTIONAL) ? mapped_modifier(pr, n, JS_TS_MAPPED_PLUS, JS_TS_MAPPED_MINUS, "?") : NULL;
    JsfDoc *colon = jn_typeAnnotation(n) ? S(": ") : NULL;
    JsfDoc *ta = jsf_PrintKey(pr, K_typeAnnotation);
    JsfDoc *inner = GROUP(CAT(readonly, S("["), key, S(" in "), constraint, name_type, S("]"), optional, colon, ta));
    JsfDoc *dangling = NULL;
    if (jsf_HasComment(pr, n, JSF_C_DANGLING, NULL, NULL)) {
        JsfDoc *d = jsf_PrintDanglingComments(pr, false, NULL, NULL, K_None);
        dangling = GROUP(CAT(d, HARDLINE));
    }
    return GROUPB(CAT(S("{"), INDENT(CAT(bl, dangling, inner, pr->opts->semi ? IFBREAK(S(";"), NULL) : NULL)), bl,
                      S("}")),
                  should_break);
}

// ---------------------------------------------------------------- cast-expression.js

JsfDoc *jsf_PrintBinaryCastExpression(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsNode *p = jsf_parent(pr);
    const JsfKey k = jsf_key(pr);
    JsfParts parts = {0};
    PUSH(parts, jsf_PrintKey(pr, K_expression));
    PUSH(parts, n->type == JSN_TSAsExpression ? S(" as ") : S(" satisfies "));
    PUSH(parts, jsf_PrintKey(pr, K_typeAnnotation));
    if ((k == K_callee && jsf_IsCallExpression(p)) || (k == K_object && jsf_IsMemberExpression(p))) {
        JsfParts inner = {0};
        PUSH(inner, SOFTLINE);
        jdoc_push_all(pr->a, &inner, &parts);
        return GROUP(CAT(INDENT(cat_parts(pr, &inner)), SOFTLINE));
    }
    return cat_parts(pr, &parts);
}

// ---------------------------------------------------------------- decorators.js

bool jsf_HasNewlineBetweenOrAfterDecorators(JsfPrinter *pr, const JsNode *n) {
    const JsNodeList *ds = &jn_decorators(n);
    for (uint32_t i = 0; i < ds->count; i++) {
        if (jsf_HasNewline(pr, ds->items[i]->end, false)) return true;
    }
    return false;
}

static bool HasDecoratorsBeforeExport(const JsNode *n) {
    if (!n || (n->type != JSN_ExportDefaultDeclaration && n->type != JSN_ExportNamedDeclaration)) return false;
    const JsNode *d = jn_declaration(n);
    return d && jn_decorators(d).count != 0 &&
           jn_decorators(d).items[0]->start <= n->start;  // locStart: min with decorators
}

JsfDoc *jsf_PrintClassMemberDecorators(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsfParts all = jsf_PrintAll(pr, K_decorators);
    return GROUP(CAT(jdoc_join(pr->a, LINE, &all), jsf_HasNewlineBetweenOrAfterDecorators(pr, n) ? HARDLINE : LINE));
}

JsfDoc *jsf_PrintDecoratorsBeforeExport(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    if (!HasDecoratorsBeforeExport(n)) return NULL;
    jsf_push(pr, K_declaration);
    JsfParts printed = jsf_PrintAll(pr, K_decorators);
    jsf_pop(pr);
    return CAT(jdoc_join(pr->a, HARDLINE, &printed), HARDLINE);
}

JsfDoc *jsf_PrintDecorators(JsfPrinter *pr) {
    JsNode *n = jsf_node(pr);
    JsNode *p = jsf_parent(pr);
    if (jn_decorators(n).count == 0 || HasDecoratorsBeforeExport(p) || jsf_IsIgnored(pr)) return NULL;
    const bool should_break = n->type == JSN_ClassExpression || n->type == JSN_ClassDeclaration ||
                              jsf_HasNewlineBetweenOrAfterDecorators(pr, n);
    const bool export_decl = jsf_key(pr) == K_declaration && p &&
                             (p->type == JSN_ExportDefaultDeclaration || p->type == JSN_ExportNamedDeclaration ||
                              p->type == JSN_ExportAllDeclaration);
    JsfParts all = jsf_PrintAll(pr, K_decorators);
    return CAT(export_decl ? HARDLINE : should_break ? pr->a->break_parent : NULL, jdoc_join(pr->a, LINE, &all), LINE);
}

// ---------------------------------------------------------------- typescript.js

JsfDoc *jsf_PrintTypescript(JsfPrinter *pr, const JsfArgs *a) {
    JsNode *n = jsf_node(pr);
    if (jsf_IsTsKeywordType(n)) {
        // "TSAnyKeyword" -> "any"
        StrView name = sv_from_cstr(js_node_type_name(n->type));
        name = sv_sub(name, 2, name.len - 9);
        Str lower = str_from(name);
        str_ascii_lower(&lower);
        JsfDoc *d = jdoc_own(pr->a, str_view(&lower));
        str_free(&lower);
        return d;
    }
    JsfDoc *semi = pr->opts->semi ? S(";") : NULL;
    switch (n->type) {
        case JSN_TSThisType:
            return S("this");
        case JSN_TSTypeAssertion: {
            const bool should_break_after_cast =
                !(jsf_IsArrayExpression(jn_expression(n)) || jsf_IsObjectExpression(jn_expression(n)));
            JsfDoc *ta = jsf_PrintKey(pr, K_typeAnnotation);
            JsfDoc *cast_group = GROUP(CAT(S("<"), INDENT(CAT(SOFTLINE, ta)), SOFTLINE, S(">")));
            if (should_break_after_cast) {
                JsfDoc *e0 = jsf_PrintKey(pr, K_expression);
                JsfDoc *expr_contents =
                    CAT(IFBREAK(S("("), NULL), INDENT(CAT(SOFTLINE, e0)), SOFTLINE, IFBREAK(S(")"), NULL));
                JsfDoc *e1 = jsf_PrintKey(pr, K_expression);
                JsfDoc *s0 = CAT(cast_group, e1);
                JsfDoc *s1 = CAT(cast_group, GROUPB(expr_contents, true));
                JsfDoc *e2 = jsf_PrintKey(pr, K_expression);
                JsfDoc *s2 = CAT(cast_group, e2);
                JsfDoc *states_items[3] = {s0, s1, s2};
                JsfParts states = {states_items, 3, 3};
                return jdoc_conditional_group(pr->a, &states, false);
            }
            JsfDoc *e = jsf_PrintKey(pr, K_expression);
            return GROUP(CAT(cast_group, e));
        }
        case JSN_TSDeclareFunction:
            return jsf_PrintFunction(pr, a);  // an ArgExpansionBailout passes straight through
        case JSN_TSExportAssignment: {
            JsfDoc *e = jsf_PrintKey(pr, K_expression);
            return CAT(S("export = "), e, semi);
        }
        case JSN_TSModuleBlock:
            return jsf_PrintBlock(pr);
        case JSN_TSInterfaceBody:
        case JSN_TSTypeLiteral:
            return jsf_PrintObject(pr);
        case JSN_TSTypeAliasDeclaration:
            return jsf_PrintTypeAlias(pr);
        case JSN_TSQualifiedName: {
            JsfDoc *l = jsf_PrintKey(pr, K_left);
            JsfDoc *r = jsf_PrintKey(pr, K_right);
            return CAT(l, S("."), r);
        }
        case JSN_TSAbstractMethodDefinition:
            return jsf_PrintClassMethod(pr);
        case JSN_TSAbstractAccessorProperty:
        case JSN_TSAbstractPropertyDefinition:
            return jsf_PrintClassProperty(pr);
        case JSN_TSInterfaceHeritage:
        case JSN_TSClassImplements:
        case JSN_TSInstantiationExpression: {
            JsfDoc *e = jsf_PrintKey(pr, K_expression);
            JsfDoc *t = jsf_PrintKey(pr, K_typeArguments);
            return CAT(e, t);
        }
        case JSN_TSTemplateLiteralType:
            return jsf_PrintTemplateLiteral(pr);
        case JSN_TSNamedTupleMember: {
            JsfDoc *l = jsf_PrintKey(pr, K_label);
            JsfDoc *t = jsf_PrintKey(pr, K_elementType);
            return CAT(l, jn_has_ts(n, JS_TS_OPTIONAL) ? S("?") : NULL, S(": "), t);
        }
        case JSN_TSRestType: {
            JsfDoc *t = jsf_PrintKey(pr, K_typeAnnotation);
            return CAT(S("..."), t);
        }
        case JSN_TSOptionalType: {
            JsfDoc *t = jsf_PrintKey(pr, K_typeAnnotation);
            return CAT(t, S("?"));
        }
        // JSDoc types (js_parse.h): printed back as written, like prettier's
        // printJSDocType (the inner type is typeAnnotation.typeAnnotation)
        case JSN_TSJSDocAllType:
            return S("*");
        case JSN_TSJSDocUnknownType:
            return S("?");
        case JSN_TSJSDocNullableType:
        case JSN_TSJSDocNonNullableType:
        case JSN_TSJSDocOptionalType: {
            jsf_push(pr, K_typeAnnotation);
            JsfDoc *inner = jsf_PrintKey(pr, K_typeAnnotation);
            jsf_pop(pr);
            JsfDoc *mark = n->type == JSN_TSJSDocNullableType   ? S("?")
                           : n->type == JSN_TSJSDocOptionalType ? S("=")
                                                                : S("!");
            if (n->type == JSN_TSJSDocOptionalType || jn_has_ts(n, JS_TS_POSTFIX)) return CAT(inner, mark);
            return CAT(mark, inner);
        }
        case JSN_TSJSDocFunctionType: {
            JsfParts all = jsf_PrintAll(pr, K_params);
            JsfDoc *joined = jdoc_join(pr->a, S(", "), &all);
            JsfDoc *rt = jsf_PrintTypeAnnotationProperty(pr, K_returnType);
            return CAT(S("function("), joined, S(")"), rt);
        }
        case JSN_TSInterfaceDeclaration:
            return jsf_PrintInterface(pr);
        case JSN_TSTypeParameterDeclaration:
        case JSN_TSTypeParameterInstantiation:
            return jsf_PrintTypeParameters(pr, K_params);
        case JSN_TSTypeParameter:
            return jsf_PrintTypeParameter(pr);
        case JSN_TSAsExpression:
        case JSN_TSSatisfiesExpression:
            return jsf_PrintBinaryCastExpression(pr);
        case JSN_TSArrayType: {
            JsfDoc *t = jsf_PrintKey(pr, K_elementType);
            return CAT(t, S("[]"));
        }
        case JSN_TSPropertySignature: {
            JsfDoc *key = jsf_PrintPropertyKey(pr);
            JsfDoc *optional = jsf_PrintOptionalToken(pr);
            JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
            return CAT(jn_has_ts(n, JS_TS_READONLY) ? S("readonly ") : NULL, key, optional, ta);
        }
        case JSN_TSParameterProperty: {
            JsfDoc *access = jsf_PrintAccessibilityToken(pr);
            JsfDoc *param = jsf_PrintKey(pr, K_parameter);
            return CAT(access, jn_has_ts(n, JS_TS_STATIC) ? S("static ") : NULL,
                       jn_has_ts(n, JS_TS_OVERRIDE) ? S("override ") : NULL,
                       jn_has_ts(n, JS_TS_READONLY) ? S("readonly ") : NULL, param);
        }
        case JSN_TSTypeQuery: {
            JsfDoc *e = jsf_PrintKey(pr, K_exprName);
            JsfDoc *t = jsf_PrintKey(pr, K_typeArguments);
            return CAT(S("typeof "), e, t);
        }
        case JSN_TSIndexSignature: {
            JsfDoc *trailing = jn_parameters(n).count > 1 ? IFBREAK(S(","), NULL) : NULL;
            JsfParts all = jsf_PrintAll(pr, K_parameters);
            JsfDoc *params_group =
                GROUP(CAT(INDENT(CAT(SOFTLINE, jdoc_join(pr->a, CAT(S(", "), SOFTLINE), &all))), trailing, SOFTLINE));
            const bool is_class_member = jsf_parent(pr)->type == JSN_ClassBody && jsf_key(pr) == K_body;
            JsfDoc *ta = jsf_PrintTypeAnnotationProperty(pr, K_typeAnnotation);
            return CAT(is_class_member && jn_has_ts(n, JS_TS_STATIC) ? S("static ") : NULL,
                       jn_has_ts(n, JS_TS_READONLY) ? S("readonly ") : NULL, S("["), params_group, S("]"), ta,
                       is_class_member ? semi : NULL);
        }
        case JSN_TSTypePredicate:
            return jsf_PrintTypePredicate(pr);
        case JSN_TSNonNullExpression: {
            JsfDoc *e = jsf_PrintKey(pr, K_expression);
            return CAT(e, S("!"));
        }
        case JSN_TSImportType: {
            JsfDoc *call_args = jsf_PrintCallArguments(pr);
            JsfDoc *qualifier = NULL;
            if (jn_qualifier(n)) {
                JsfDoc *q = jsf_PrintKey(pr, K_qualifier);
                qualifier = CAT(S("."), q);
            }
            JsfDoc *t = jsf_PrintKey(pr, K_typeArguments);
            return CAT(S("import"), call_args, qualifier, t);
        }
        case JSN_TSLiteralType:
            return jsf_PrintKey(pr, K_literal);
        case JSN_TSIndexedAccessType: {
            JsfDoc *o = jsf_PrintKey(pr, K_objectType);
            JsfDoc *i = jsf_PrintKey(pr, K_indexType);
            return CAT(o, S("["), i, S("]"));
        }
        case JSN_TSTypeOperator: {
            JsfDoc *t = jsf_PrintKey(pr, K_typeAnnotation);
            return CAT(SV(n->op), S(" "), t);
        }
        case JSN_TSMappedType:
            return jsf_PrintMappedType(pr);
        case JSN_TSMethodSignature: {
            const bool computed = jn_has(n, JS_FLAG_COMPUTED);
            JsfDoc *access = jsf_PrintAccessibilityToken(pr);
            JsfDoc *kind = n->kind.len != 0 && !sv_eq_cstr(n->kind, "method") ? CAT(SV(n->kind), S(" ")) : NULL;
            JsfDoc *key = jsf_PrintKey(pr, K_key);
            JsfDoc *optional = jsf_PrintOptionalToken(pr);
            JsfParts parts = {0};
            PUSH(parts, access);
            PUSH(parts, kind);
            PUSH(parts, computed ? S("[") : NULL);
            PUSH(parts, key);
            PUSH(parts, computed ? S("]") : NULL);
            PUSH(parts, optional);
            JsfDoc *params = jsf_PrintFunctionParameters(pr, false, true);
            const JsfKey rk = jn_returnType(n) ? K_returnType : K_typeAnnotation;
            JsfDoc *return_type = jsf_Child(n, rk) ? jsf_PrintTypeAnnotationProperty(pr, rk) : NULL;
            const bool group_params = jsf_ShouldGroupFunctionParameters(pr, n, return_type);
            PUSH(parts, group_params ? GROUP(params) : params);
            if (jsf_Child(n, rk)) PUSH(parts, GROUP(return_type));
            return GROUP(cat_parts(pr, &parts));
        }
        case JSN_TSNamespaceExportDeclaration: {
            JsfDoc *id = jsf_PrintKey(pr, K_id);
            return CAT(S("export as namespace "), id, semi);
        }
        case JSN_TSEnumDeclaration: {
            JsfDoc *declare = jsf_PrintDeclareToken(pr);
            JsfDoc *id = jsf_PrintKey(pr, K_id);
            JsfDoc *body = jsf_PrintKey(pr, K_body);
            return CAT(declare, jn_has_ts(n, JS_TS_CONST) ? S("const ") : NULL, S("enum "), id, S(" "), body);
        }
        case JSN_TSEnumBody:
            return jsf_PrintObject(pr);
        case JSN_TSEnumMember: {
            JsfDoc *id = jsf_PrintKey(pr, K_id);
            if (jn_has(n, JS_FLAG_COMPUTED)) id = CAT(S("["), id, S("]"));
            if (!jn_initializer(n)) return id;
            JsfDoc *init = jsf_PrintKey(pr, K_initializer);
            return CAT(id, S(" = "), init);
        }
        case JSN_TSImportEqualsDeclaration: {
            JsfDoc *id = jsf_PrintKey(pr, K_id);
            JsfDoc *ref = jsf_PrintKey(pr, K_moduleReference);
            return CAT(S("import "), jn_has_ts(n, JS_TS_TYPE_ONLY) ? S("type ") : NULL, id, S(" = "), ref, semi);
        }
        case JSN_TSExternalModuleReference: {
            JsfDoc *e = jsf_PrintKey(pr, K_expression);
            return CAT(S("require("), e, S(")"));
        }
        case JSN_TSModuleDeclaration: {
            JsfParts parts = {0};
            JsNode *p = jsf_parent(pr);
            const bool parent_is_decl = p->type == JSN_TSModuleDeclaration;
            const bool body_is_decl = jsf_Is(jn_body(n), JSN_TSModuleDeclaration);
            if (parent_is_decl) {
                PUSH(parts, S("."));
            } else {
                PUSH(parts, jsf_PrintDeclareToken(pr));
                if (!sv_eq_cstr(n->kind, "global")) {
                    PUSH(parts, SV(n->kind));
                    PUSH(parts, S(" "));
                }
            }
            PUSH(parts, jsf_PrintKey(pr, K_id));
            if (body_is_decl) {
                PUSH(parts, jsf_PrintKey(pr, K_body));
            } else if (jn_body(n)) {
                PUSH(parts, S(" "));
                PUSH(parts, GROUP(jsf_PrintKey(pr, K_body)));
            } else {
                PUSH(parts, semi);
            }
            return cat_parts(pr, &parts);
        }
        case JSN_TSConditionalType:
            return jsf_PrintTernary(pr);
        case JSN_TSInferType: {
            JsfDoc *t = jsf_PrintKey(pr, K_typeParameter);
            return CAT(S("infer "), t);
        }
        case JSN_TSIntersectionType:
            return jsf_PrintIntersectionType(pr);
        case JSN_TSUnionType:
            return jsf_PrintUnionType(pr);
        case JSN_TSFunctionType:
        case JSN_TSCallSignatureDeclaration:
        case JSN_TSConstructorType:
        case JSN_TSConstructSignatureDeclaration:
            return jsf_PrintFunctionType(pr);
        case JSN_TSTupleType:
            return jsf_PrintArray(pr);
        case JSN_TSTypeReference: {
            JsfDoc *name = jsf_PrintKey(pr, K_typeName);
            JsfDoc *t = jsf_PrintKey(pr, K_typeArguments);
            return CAT(name, t);
        }
        case JSN_TSTypeAnnotation:
            return jsf_PrintTypeAnnotation(pr);
        case JSN_TSEmptyBodyFunctionExpression:
            return jsf_PrintMethodValue(pr);
        default:
            // throw UnsupportedNode{n}
            if (pr->abort == JSF_ABORT_NONE) {
                pr->abort = JSF_ABORT_UNSUPPORTED;
                pr->unsupported = n;
            }
            return NULL;
    }
}
