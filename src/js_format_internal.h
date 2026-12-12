#ifndef MEP_JS_FORMAT_INTERNAL_H
#define MEP_JS_FORMAT_INTERNAL_H

// Internals of mep's JavaScript formatter (js_format.h): Prettier 3.6.2's
// estree printer, comment attachment and AstPath, ported over js_parse's
// ESTree (js_parse.h). Each function carries the name of the Prettier
// function it ports (jsf_PrintArrowFunction is printArrowFunction), so a
// difference from `prettier` can be chased by reading the two side by side:
//
//   js_format.c           core: parse, postprocess, print, self-check
//   js_format_comments.c  main/comments/attach.js, print.js and
//                         language-js/comments/handle-comments.js
//   js_format_util.c      language-js/utils/index.js, needs-parens.js,
//                         utils/{skip,has-newline,...}.js
//   js_format_print.c     print/index.js, estree.js, statement, block,
//                         class, module, literal, property, misc
//   js_format_expr.c      member(-chain), call(-arguments), assignment,
//                         binaryish, ternary, arrow, function(-params),
//                         object, array, template-literal
//   js_format_jsx.c       print/jsx.js
//
//   js_format_ts.c        print/typescript.js, type-annotation.js,
//                         type-parameters.js, interface.js, enum.js,
//                         mapped-type.js, cast-expression.js, decorators.js
//
// TypeScript: the printer dispatches on the JsNodeType; TS node kinds go to
// jsf_PrintTypescript (print/typescript.js) from jsf_PrintEstree, the TS
// parts of the shared printers (type annotations, type parameters,
// modifiers) sit in the estree printers where Prettier has them, and
// jsf_NeedsParens has the TS rules.
//
// Failure without exceptions. The C++ threw three exceptions; here they are
// flags on the printer:
//   - pr->abort (BudgetExceeded: the doc or print-call budget; and
//     UnsupportedNode: a node kind the printer has no case for, with
//     pr->unsupported the node): the first one set wins. Once set, jsf_Print*
//     and jsf_MainPrint return NULL without printing, so every frame still
//     running finishes quickly; the result is discarded and the formatter
//     refuses the input, as the C++ did when the exception reached Format.
//   - pr->bailout (ArgExpansionBailout, thrown by printArrowFunction /
//     printFunctionParameters when an expanded argument would break): the
//     frames between the throw and printCallArguments' catch return at
//     once when it is set (`if (pr->bailout) return NULL;` after each call
//     that can lead to a throw site), so nothing runs that the exception
//     skipped; printCallArguments clears it and falls back, as the catch did.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/map.h"
#include "base/str.h"
#include "js_format.h"
#include "js_format_doc.h"
#include "js_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

// ESTree field names (Prettier's path.call(print, "callee") keys).
typedef enum JsfKey {
    K_None,
    K_id, K_left, K_test, K_object, K_callee, K_key, K_block, K_discriminant, K_tag, K_label, K_argument,
    K_expression, K_meta, K_openingElement, K_openingFragment, K_local, K_param, K_declaration, K_name,
    K_init, K_right, K_consequent, K_property, K_value, K_handler, K_quasi, K_superClass, K_source,
    K_closingElement, K_closingFragment, K_nspace,
    K_update, K_alternate, K_finalizer, K_options, K_exported, K_imported,
    K_body,
    K_params, K_elements, K_properties, K_arguments, K_quasis, K_declarations, K_cases, K_specifiers, K_children,
    K_expressions, K_attributes,
    // TypeScript (js_parse.h "TypeScript fields")
    K_typeAnnotation, K_typeParameters, K_returnType, K_typeArguments,  // ts[0..3]
    K_decorators, K_implements,                                         // tslist[0..1]
    K_typeName, K_objectType, K_checkType, K_typeParameter, K_literal, K_exprName, K_parameterName, K_parameter,
    K_qualifier,                                                                      // kid[0]
    K_elementType, K_indexType, K_extendsType, K_constraint, K_initializer, K_moduleReference,  // kid[1]
    K_trueType, K_defaultType, K_nameType,                                            // kid[2]
    K_falseType,                                                                      // kid[3]
    K_types, K_elementTypes, K_members, K_parameters, K_extends_,  // list[0]
    K_template_types,                                              // list[1] (TSTemplateLiteralType `types`)
} JsfKey;

// The node in field `k` of `n` (NULL when the field is a list or empty).
JsNode *jsf_Child(const JsNode *n, JsfKey k);
// The list in field `k` of `n` (NULL when it is not a list field there).
const JsNodeList *jsf_ListOf(const JsNode *n, JsfKey k);

typedef enum JsfPlacement { JSF_PLACE_NONE, JSF_PLACE_OWN_LINE, JSF_PLACE_END_OF_LINE, JSF_PLACE_REMAINING } JsfPlacement;

typedef struct JsfComment {
    bool block;
    StrView value;
    uint32_t start, end;
    bool leading, trailing, printed;
    bool ignored;  // inside a prettier-ignore'd node (printedComments)
    uint8_t placement;  // JsfPlacement
    JsNode *enclosing;
    JsNode *preceding;
    JsNode *following;
    uint8_t marker;  // JsfKey: addDanglingComment(node, comment, marker)
    bool unignore;   // a prettier-ignore handled by handle-comments.js
} JsfComment;

// A list of comments (std::vector<CommentRec*>), heap.
typedef struct JsfComments {
    JsfComment **items;
    size_t len, cap;
} JsfComments;

// A node list (std::vector<Node*>), grown in the doc arena.
typedef struct JsfNodes {
    JsNode **items;
    size_t len, cap;
} JsfNodes;

// CommentCheckFlags.
enum {
    JSF_C_LEADING = 1u << 1,
    JSF_C_TRAILING = 1u << 2,
    JSF_C_DANGLING = 1u << 3,
    JSF_C_BLOCK = 1u << 4,
    JSF_C_LINE = 1u << 5,
    JSF_C_PRETTIER_IGNORE = 1u << 6,
    JSF_C_FIRST = 1u << 7,
    JSF_C_LAST = 1u << 8,
};

typedef enum JsfLayout {
    JSF_LAYOUT_NONE,
    JSF_LAYOUT_BREAK_AFTER_OPERATOR,
    JSF_LAYOUT_NEVER_BREAK_AFTER_OPERATOR,
    JSF_LAYOUT_FLUID,
    JSF_LAYOUT_BREAK_LHS,
    JSF_LAYOUT_CHAIN,
    JSF_LAYOUT_CHAIN_TAIL,
    JSF_LAYOUT_CHAIN_TAIL_ARROW_CHAIN,
    JSF_LAYOUT_ONLY_LEFT,
} JsfLayout;

// The `args` of print(selector, args).
typedef struct JsfArgs {
    bool expand_first;
    bool expand_last;
    uint8_t layout;  // JsfLayout
} JsfArgs;

typedef struct JsfFrame {
    JsNode *node;
    uint8_t key;  // JsfKey
    int index;    // -1 when not in a list
    const JsNodeList *list;
} JsfFrame;

typedef enum JsfAbort { JSF_ABORT_NONE, JSF_ABORT_BUDGET, JSF_ABORT_UNSUPPORTED } JsfAbort;

// Callbacks (the C++ lambdas / std::function parameters): a function
// pointer plus a context pointer for what the lambda captured.
typedef bool (*JsfCommentPred)(JsfComment *c, void *ctx);
typedef bool (*JsfNodePred)(const JsNode *n, void *ctx);
typedef bool (*JsfPathPred)(JsNode *n, JsfKey k, void *ctx);  // Printer::Pred (path.match)
typedef struct JsfPathPredFn {
    JsfPathPred fn;  // NULL matches anything (a JS `undefined` predicate)
    void *ctx;
} JsfPathPredFn;

typedef struct JsfTrailingPrinted {
    JsfDoc *doc;
    bool is_block;
    bool has_line_suffix;
} JsfTrailingPrinted;

typedef struct JsfSeparate {
    JsfDoc *leading;
    JsfDoc *trailing;
    bool any;
} JsfSeparate;

// Printer. The node side tables (C++ unordered_maps keyed by node) are
// IntMaps keyed by the node's address; their values are what the comments
// say. A value pointer from intmap_get/put is valid only until the next put
// into the same map, so values that are lists are pointers to lists that
// live elsewhere.
typedef struct JsfPrinter {
    const JsFormatOptions *opts;
    JsfDocArena *a;
    StrView text;

    size_t print_calls;
    size_t print_limit;  // SIZE_MAX: none

    // failure flags (see the top of this file)
    uint8_t abort;  // JsfAbort
    const JsNode *unsupported;
    bool bailout;

    // AstPath
    ARRAY(JsfFrame) stack;

    IntMap comments_of;      // node -> JsfComments * (heap; freed with the printer)
    IntMap parenthesized;    // node -> bool
    IntMap cache;            // node -> JsfDoc *
    IntMap heritage_ids;     // node -> JsfGroupId
    IntMap type_params_ids;  // node -> JsfGroupId
    IntMap prettier_ignore;  // node -> bool (node.prettierIgnore; a set)
    IntMap child_cache;      // node -> JsfNodes * (in the doc arena)
    JsfComments all_comments;
    Arena synthetic;         // synthetic nodes, node lists and their items
    bool in_jest_each;
} JsfPrinter;

void jsf_printer_init(JsfPrinter *pr, StrView text, const JsFormatOptions *opts, JsfDocArena *a);
void jsf_printer_free(JsfPrinter *pr);

/** @brief A node the printer makes (std::deque<Node> synthetic_): zeroed, loc lines 1, freed with the printer. */
JsNode *jsf_synthetic_node(JsfPrinter *pr);
/** @brief A node list in the printer's synthetic storage, copied from `items`. */
JsNodeList *jsf_synthetic_list(JsfPrinter *pr, JsNode *const *items, size_t n);

void jsf_nodes_push(JsfPrinter *pr, JsfNodes *v, JsNode *n);
void jsf_comments_push(JsfComments *v, JsfComment *c);  // heap (comments_of, all_comments)
void jsf_comments_push_tmp(JsfPrinter *pr, JsfComments *v, JsfComment *c);  // grows in the doc arena
/** @brief A printf-formatted string in the doc arena. */
StrView jsf_printf(JsfPrinter *pr, const char *fmt, ...) MEP_PRINTF(2, 3);
/** @brief A copy of `s` in the doc arena. */
StrView jsf_strdup(JsfPrinter *pr, StrView s);
/** @brief The concatenation of `n` StrView arguments, in the doc arena. */
StrView jsf_cat(JsfPrinter *pr, int n, ...);

// attachComments + printAstToDoc. jsf_Attach copies `comments` (the
// pointers) into pr->all_comments; the caller keeps and frees its list.
void jsf_Attach(JsfPrinter *pr, JsNode *program, JsfComments *comments);
JsfDoc *jsf_PrintProgram(JsfPrinter *pr, JsNode *program);
// ensureAllCommentsPrinted: the first comment never printed, or NULL.
const JsfComment *jsf_UnprintedComment(const JsfPrinter *pr);

// Node side data.
JsfComments *jsf_CommentsOf(JsfPrinter *pr, const JsNode *n);  // NULL when none
bool jsf_Parenthesized(const JsfPrinter *pr, const JsNode *n);
void jsf_SetParenthesized(JsfPrinter *pr, const JsNode *n);

// ---- AstPath
JsNode *jsf_node(const JsfPrinter *pr);
JsNode *jsf_parent(const JsfPrinter *pr);
JsNode *jsf_grandparent(const JsfPrinter *pr);
JsNode *jsf_GetParentNode(const JsfPrinter *pr, size_t count);
JsfKey jsf_key(const JsfPrinter *pr);
int jsf_index(const JsfPrinter *pr);
bool jsf_IsRoot(const JsfPrinter *pr);
bool jsf_IsLast(const JsfPrinter *pr);
JsNode *jsf_Next(const JsfPrinter *pr);
bool jsf_Match(const JsfPrinter *pr, const JsfPathPredFn *preds, size_t n);
JsNode *jsf_FindAncestor(const JsfPrinter *pr, JsfNodePred pred, void *ctx);
// path.call(fn, k) / path.each / call at index: push the child's frame, run
// the code, pop it (Call: jsf_push; ...; jsf_pop). CallAt / Each frames
// carry the list and index.
void jsf_push(JsfPrinter *pr, JsfKey k);
void jsf_push_at(JsfPrinter *pr, JsfKey k, int i);
void jsf_pop(JsfPrinter *pr);

// ---- printing (ast-to-doc.js mainPrint)
JsfDoc *jsf_Print(JsfPrinter *pr);                                   // print() on the current path
JsfDoc *jsf_PrintKey(JsfPrinter *pr, JsfKey k);                      // print("k")
JsfDoc *jsf_PrintArgs(JsfPrinter *pr, JsfKey k, const JsfArgs *a);  // print("k", args) -- never cached
JsfDoc *jsf_PrintAt(JsfPrinter *pr, JsfKey k, int i);               // print(["k", i])
JsfParts jsf_PrintAll(JsfPrinter *pr, JsfKey k);                     // path.map(print, "k")
JsfDoc *jsf_MainPrint(JsfPrinter *pr, const JsfArgs *a);
JsfDoc *jsf_CallPluginPrint(JsfPrinter *pr, const JsfArgs *a);

// ---- print/index.js, estree.js
JsfDoc *jsf_PrintNode(JsfPrinter *pr, const JsfArgs *a);
JsfDoc *jsf_PrintWithoutParens(JsfPrinter *pr, const JsfArgs *a);
JsfDoc *jsf_PrintEstree(JsfPrinter *pr, const JsfArgs *a);
JsfDoc *jsf_PrintIgnored(JsfPrinter *pr);
typedef JsfDoc *(*JsfDocFn)(JsfPrinter *pr, JsfDoc *d, void *ctx);
JsfDoc *jsf_InheritLabel(JsfPrinter *pr, JsfDoc *doc, JsfDocFn fn, void *ctx);
bool jsf_ShouldPrintLeadingSemicolon(JsfPrinter *pr);
bool jsf_ExpressionNeedsAsiProtection(JsfPrinter *pr);
bool jsf_IsDirectiveLiteral(const JsfPrinter *pr);
JsfDoc *jsf_PrintCallee(JsfPrinter *pr);

// ---- main/comments/print.js
JsfDoc *jsf_PrintComment(JsfPrinter *pr, JsfComment *c);
JsfDoc *jsf_PrintLeadingComment(JsfPrinter *pr, JsfComment *c);
JsfTrailingPrinted jsf_PrintTrailingComment(JsfPrinter *pr, JsfComment *c, const JsfTrailingPrinted *prev);
// filter NULL: every comment; marker K_None: any.
JsfDoc *jsf_PrintDanglingComments(JsfPrinter *pr, bool indent, JsfCommentPred filter, void *ctx, JsfKey marker);
JsfSeparate jsf_PrintCommentsSeparately(JsfPrinter *pr);
JsfDoc *jsf_PrintComments(JsfPrinter *pr, JsfDoc *doc);  // printComments(path, doc)

// ---- comment queries (utils/index.js); fn NULL: no extra test
bool jsf_HasComment(JsfPrinter *pr, const JsNode *n, uint32_t flags, JsfCommentPred fn, void *ctx);
JsfComments jsf_GetComments(JsfPrinter *pr, const JsNode *n, uint32_t flags, JsfCommentPred fn, void *ctx);  // doc arena
bool jsf_HasNodeIgnoreComment(JsfPrinter *pr, const JsNode *n);
bool jsf_HasLeadingOwnLineComment(JsfPrinter *pr, const JsNode *n);
bool jsf_NeedsHardlineAfterDanglingComment(JsfPrinter *pr, const JsNode *n);
bool jsf_IsIgnored(JsfPrinter *pr);
bool jsf_HasJsxIgnoreComment(JsfPrinter *pr);
bool jsf_WillPrintOwnComments(JsfPrinter *pr);

// ---- text helpers (utils/*.js); JSF_NO_INDEX is Prettier's `false`
#define JSF_NO_INDEX INT64_MIN
int jsf_CharAt(const JsfPrinter *pr, int64_t i);  // -1 outside the text
int64_t jsf_SkipSpaces(const JsfPrinter *pr, int64_t i, bool backwards);
int64_t jsf_SkipToLineEnd(const JsfPrinter *pr, int64_t i);
int64_t jsf_SkipEverythingButNewLine(const JsfPrinter *pr, int64_t i);
int64_t jsf_SkipNewline(const JsfPrinter *pr, int64_t i, bool backwards);
int64_t jsf_SkipInlineComment(const JsfPrinter *pr, int64_t i);
int64_t jsf_SkipTrailingComment(const JsfPrinter *pr, int64_t i);
bool jsf_HasNewline(const JsfPrinter *pr, int64_t i, bool backwards);
bool jsf_HasNewlineInRange(const JsfPrinter *pr, int64_t start, int64_t end);
bool jsf_IsNextLineEmptyAfterIndex(const JsfPrinter *pr, int64_t i);
bool jsf_IsNextLineEmpty(const JsfPrinter *pr, const JsNode *n);  // ...AfterIndex(n->end)
bool jsf_IsPreviousLineEmpty(const JsfPrinter *pr, int64_t i);
int64_t jsf_GetNextNonSpaceNonCommentCharacterIndex(const JsfPrinter *pr, int64_t i);
int jsf_GetNextNonSpaceNonCommentCharacter(const JsfPrinter *pr, int64_t i);
StrView jsf_GetTextWithoutComments(JsfPrinter *pr, uint32_t start, uint32_t end);  // in the doc arena
bool jsf_IsLineAfterElementEmpty(const JsfPrinter *pr, const JsNode *n);

// ---- language-js/utils/index.js
bool jsf_IsCallExpression(const JsNode *n);
bool jsf_IsMemberExpression(const JsNode *n);
bool jsf_IsCallLikeExpression(const JsNode *n);
bool jsf_IsMemberish(const JsNode *n);
JsfNodes jsf_GetCallArguments(JsfPrinter *pr, const JsNode *n);
typedef void (*JsfIndexFn)(JsfPrinter *pr, int i, void *ctx);
void jsf_IterateCallArgumentsPath(JsfPrinter *pr, JsfIndexFn fn, void *ctx);
JsfDoc *jsf_PrintCallArgument(JsfPrinter *pr, int index, const JsfArgs *a);  // print(getCallArgumentSelector(node, i), args)
JsfNodes jsf_GetFunctionParameters(JsfPrinter *pr, const JsNode *n);
bool jsf_HasRestParameter(const JsNode *n);
bool jsf_IsSimpleCallArgument(JsfPrinter *pr, const JsNode *n, int depth);  // depth default 2
bool jsf_IsLoneShortArgument(JsfPrinter *pr, const JsNode *n);
bool jsf_IsTestCall(JsfPrinter *pr, const JsNode *n, const JsNode *parent);  // parent default NULL
bool jsf_IsFunctionCompositionArgs(JsfPrinter *pr, const JsfNodes *args);
bool jsf_IsLongCurriedCallExpression(const JsfPrinter *pr);
bool jsf_IsTemplateOnItsOwnLine(const JsfPrinter *pr, const JsNode *n);
bool jsf_IsSimpleExpressionByNodeCount(const JsNode *n, int max);  // max default 5
bool jsf_StartsWithNoLookaheadToken(const JsNode *n, JsfNodePred pred, void *ctx);
bool jsf_HasNakedLeftSide(const JsNode *n);
JsNode *jsf_GetLeftSide(const JsNode *n);
JsfKey jsf_GetLeftSideKey(const JsNode *n, int *index);
bool jsf_IsJsxWhitespaceExpression(JsfPrinter *pr, const JsNode *n);
bool jsf_IsMeaningfulJsxText(const JsNode *n);

// ---- needs-parens.js, semicolon.js
bool jsf_NeedsParens(JsfPrinter *pr);
bool jsf_ShouldWrapFunctionForExportDefault(JsfPrinter *pr);
bool jsf_ShouldAddParenthesesToChainElement(const JsfPrinter *pr);
bool jsf_IsPathInForStatementInitializer(const JsfPrinter *pr);

// ---- printers (one per Prettier function)
JsfDoc *jsf_PrintStatementSequence(JsfPrinter *pr, JsfKey k);
JsfDoc *jsf_PrintBlock(JsfPrinter *pr);
JsfDoc *jsf_PrintBlockBody(JsfPrinter *pr);
JsfDoc *jsf_PrintExpressionStatement(JsfPrinter *pr);
JsfDoc *jsf_PrintVariableDeclaration(JsfPrinter *pr);
JsfDoc *jsf_PrintIf(JsfPrinter *pr);
JsfDoc *jsf_PrintFor(JsfPrinter *pr);
JsfDoc *jsf_PrintTry(JsfPrinter *pr);
JsfDoc *jsf_PrintCatch(JsfPrinter *pr);
JsfDoc *jsf_PrintSwitch(JsfPrinter *pr);
JsfDoc *jsf_PrintSwitchCase(JsfPrinter *pr);
JsfDoc *jsf_PrintReturnOrThrow(JsfPrinter *pr, StrView keyword);
bool jsf_ReturnArgumentHasLeadingComment(JsfPrinter *pr, const JsNode *arg);
JsfDoc *jsf_AdjustClause(JsfPrinter *pr, const JsNode *n, JsfDoc *clause, bool force_space);
JsfDoc *jsf_PrintLiteral(JsfPrinter *pr);
JsfDoc *jsf_PrintStringLiteralRaw(JsfPrinter *pr, StrView raw);
StrView jsf_PrintString(JsfPrinter *pr, StrView raw);  // in the doc arena
JsfDoc *jsf_PrintClass(JsfPrinter *pr);
JsfDoc *jsf_PrintClassBody(JsfPrinter *pr);
JsfDoc *jsf_PrintClassMethod(JsfPrinter *pr);
JsfDoc *jsf_PrintClassProperty(JsfPrinter *pr);
JsfDoc *jsf_PrintMethod(JsfPrinter *pr);
JsfDoc *jsf_PrintMethodValue(JsfPrinter *pr);
JsfDoc *jsf_PrintPropertyKey(JsfPrinter *pr);
JsfDoc *jsf_PrintProperty(JsfPrinter *pr);
bool jsf_IsStringKeySafeToUnquote(const JsfPrinter *pr, const JsNode *prop);
JsfDoc *jsf_PrintImportDeclaration(JsfPrinter *pr);
JsfDoc *jsf_PrintExportDeclaration(JsfPrinter *pr);
JsfDoc *jsf_PrintModuleSpecifiers(JsfPrinter *pr);
JsfDoc *jsf_PrintModuleSource(JsfPrinter *pr);
JsfDoc *jsf_PrintImportAttributes(JsfPrinter *pr);
JsfDoc *jsf_PrintModuleSpecifier(JsfPrinter *pr);
bool jsf_ShouldPrintSpecifiers(const JsfPrinter *pr, const JsNode *n);

JsfDoc *jsf_PrintMemberExpression(JsfPrinter *pr);
JsfDoc *jsf_PrintMemberLookup(JsfPrinter *pr);
JsfDoc *jsf_PrintOptionalToken(JsfPrinter *pr);
JsfDoc *jsf_PrintCallExpression(JsfPrinter *pr);
bool jsf_IsCommonsJsOrAmdModuleDefinition(JsfPrinter *pr);
JsfDoc *jsf_PrintMemberChain(JsfPrinter *pr);
JsfDoc *jsf_PrintCallArguments(JsfPrinter *pr);
bool jsf_CouldExpandArg(JsfPrinter *pr, const JsNode *arg, bool arrow_chain_recursion);
bool jsf_ShouldExpandLastArg(JsfPrinter *pr, const JsfNodes *args, const JsfParts *arg_docs);
bool jsf_ShouldExpandFirstArg(JsfPrinter *pr, const JsfNodes *args);
bool jsf_IsHopefullyShortCallArgument(JsfPrinter *pr, const JsNode *n);
bool jsf_IsReactHookCallWithDepsArray(JsfPrinter *pr, const JsfNodes *args);
bool jsf_IsConciselyPrintedArray(JsfPrinter *pr, const JsNode *n);

JsfDoc *jsf_PrintAssignment(JsfPrinter *pr, JsfDoc *left, JsfDoc *op, JsfKey right_key);
JsfLayout jsf_ChooseLayout(JsfPrinter *pr, JsfDoc *left, JsfKey right_key);
bool jsf_ShouldBreakAfterOperator(JsfPrinter *pr, bool has_short_key);
bool jsf_IsPoorlyBreakableMemberOrCallChain(JsfPrinter *pr, bool deep);
bool jsf_IsComplexDestructuring(const JsfPrinter *pr, const JsNode *n);
bool jsf_IsObjectPropertyWithShortKey(JsfPrinter *pr, const JsNode *n, JsfDoc *key_doc);
JsfDoc *jsf_PrintAssignmentExpression(JsfPrinter *pr);
JsfDoc *jsf_PrintVariableDeclarator(JsfPrinter *pr);

JsfDoc *jsf_PrintBinaryish(JsfPrinter *pr);
JsfParts jsf_PrintBinaryishExpressions(JsfPrinter *pr, bool is_nested, bool is_inside_parens);
bool jsf_ShouldInlineLogicalExpression(const JsNode *n);

JsfDoc *jsf_PrintTernary(JsfPrinter *pr);
bool jsf_ShouldExtraIndentForConditionalExpression(JsfPrinter *pr);

JsfDoc *jsf_PrintArrowFunction(JsfPrinter *pr, const JsfArgs *a);
JsfDoc *jsf_PrintArrowFunctionSignature(JsfPrinter *pr, const JsfArgs *a);
bool jsf_MayBreakAfterShortPrefix(JsfPrinter *pr, const JsNode *body, JsfDoc *body_doc);
bool jsf_ShouldAddParensIfNotBreak(const JsNode *n);
JsfDoc *jsf_PrintFunction(JsfPrinter *pr, const JsfArgs *a);
JsfDoc *jsf_PrintFunctionParameters(JsfPrinter *pr, bool expand_arg, bool print_type_params);
bool jsf_ShouldHugTheOnlyFunctionParameter(JsfPrinter *pr, const JsNode *n);
bool jsf_IsDecoratedFunction(const JsfPrinter *pr);
bool jsf_CanPrintParamsWithoutParens(JsfPrinter *pr, const JsNode *n);

JsfDoc *jsf_PrintObject(JsfPrinter *pr);
JsfDoc *jsf_PrintArray(JsfPrinter *pr);
JsfDoc *jsf_PrintArrayElements(JsfPrinter *pr);
JsfDoc *jsf_PrintArrayElementsConcisely(JsfPrinter *pr, JsfDoc *trailing_comma);
JsfDoc *jsf_PrintTemplateLiteral(JsfPrinter *pr);
JsfDoc *jsf_PrintTaggedTemplateLiteral(JsfPrinter *pr);
bool jsf_IsJestEachTemplateLiteral(JsfPrinter *pr);
JsfDoc *jsf_PrintJestEachTemplateLiteral(JsfPrinter *pr);
JsfDoc *jsf_PrintSequence(JsfPrinter *pr);
JsfDoc *jsf_PrintAwait(JsfPrinter *pr);
JsfDoc *jsf_PrintUnary(JsfPrinter *pr);

// jsx.js
JsfDoc *jsf_PrintJsx(JsfPrinter *pr);
JsfDoc *jsf_PrintJsxElement(JsfPrinter *pr);
JsfDoc *jsf_PrintJsxElementInternal(JsfPrinter *pr);
JsfParts jsf_PrintJsxChildren(JsfPrinter *pr, JsfDoc *jsx_whitespace, bool is_fbt);
JsfDoc *jsf_MaybeWrapJsxElementInParens(JsfPrinter *pr, JsfDoc *elem);
JsfDoc *jsf_PrintJsxAttribute(JsfPrinter *pr);
JsfDoc *jsf_PrintJsxExpressionContainer(JsfPrinter *pr);
JsfDoc *jsf_PrintJsxOpeningElement(JsfPrinter *pr);
JsfDoc *jsf_PrintJsxClosingElement(JsfPrinter *pr);
JsfDoc *jsf_PrintJsxOpeningClosingFragment(JsfPrinter *pr);
JsfDoc *jsf_PrintJsxEmptyExpression(JsfPrinter *pr);
JsfDoc *jsf_PrintJsxSpreadAttribute(JsfPrinter *pr);

// TypeScript and decorators (js_format_ts.c; tokens/heritage in print, params in expr)
JsfDoc *jsf_PrintTypescript(JsfPrinter *pr, const JsfArgs *a);
bool jsf_ShouldHugType(JsfPrinter *pr, const JsNode *n);
StrView jsf_TypeAnnotationFirstToken(JsfPrinter *pr);
JsfDoc *jsf_PrintTypeAnnotationProperty(JsfPrinter *pr, JsfKey k);  // k default K_typeAnnotation
JsfDoc *jsf_PrintTypeAnnotation(JsfPrinter *pr);
JsfDoc *jsf_PrintTypeAlias(JsfPrinter *pr);
JsfDoc *jsf_PrintIntersectionType(JsfPrinter *pr);
JsfDoc *jsf_PrintUnionType(JsfPrinter *pr);
JsfDoc *jsf_PrintFunctionType(JsfPrinter *pr);
JsfDoc *jsf_PrintTypePredicate(JsfPrinter *pr);
JsfDoc *jsf_PrintDanglingCommentsForInline(JsfPrinter *pr);
JsfDoc *jsf_PrintTypeParameters(JsfPrinter *pr, JsfKey params_key);
JsfDoc *jsf_PrintTypeParameter(JsfPrinter *pr);
JsfDoc *jsf_PrintInterface(JsfPrinter *pr);
JsfDoc *jsf_PrintMappedType(JsfPrinter *pr);
JsfDoc *jsf_PrintBinaryCastExpression(JsfPrinter *pr);
bool jsf_HasNewlineBetweenOrAfterDecorators(JsfPrinter *pr, const JsNode *n);
JsfDoc *jsf_PrintClassMemberDecorators(JsfPrinter *pr);
JsfDoc *jsf_PrintDecoratorsBeforeExport(JsfPrinter *pr);
JsfDoc *jsf_PrintDecorators(JsfPrinter *pr);
JsfDoc *jsf_PrintReturnType(JsfPrinter *pr);
JsfDoc *jsf_PrintDefiniteToken(JsfPrinter *pr);
JsfDoc *jsf_PrintDeclareToken(JsfPrinter *pr);
JsfDoc *jsf_PrintAbstractToken(JsfPrinter *pr);
JsfDoc *jsf_PrintAccessibilityToken(JsfPrinter *pr);
JsfDoc *jsf_PrintFunctionTypeParameters(JsfPrinter *pr);
bool jsf_ShouldGroupFunctionParameters(JsfPrinter *pr, const JsNode *fn, JsfDoc *return_type_doc);
bool jsf_ShouldBreakFunctionParameters(const JsfPrinter *pr, const JsNode *fn);
bool jsf_ShouldIndentOnlyHeritageClauses(JsfPrinter *pr, const JsNode *n);
JsfDoc *jsf_PrintHeritageClauses(JsfPrinter *pr, JsfKey list_key, StrView list_name);
JsfGroupId jsf_HeritageGroupId(JsfPrinter *pr, const JsNode *n);
JsfGroupId jsf_TypeParametersGroupId(JsfPrinter *pr, const JsNode *n);
bool jsf_IsCallExpressionWithComplexTypeArguments(JsfPrinter *pr, const JsNode *n);

// builders shortcuts
JsfDoc *jsf_S(JsfPrinter *pr, const char *lit);  // S("...") for a string literal
JsfDoc *jsf_Sv(JsfPrinter *pr, StrView s);        // S(view): s must outlive the arena
bool jsf_HasLabel(const JsfDoc *d, uint32_t bit);

// comments/attach.js
void jsf_DecorateComment(JsfPrinter *pr, JsNode *node, JsfComment *c, JsNode *enclosing);
const JsfNodes *jsf_SortedChildNodes(JsfPrinter *pr, JsNode *n);
void jsf_AddLeading(JsfPrinter *pr, JsNode *n, JsfComment *c);
void jsf_AddTrailing(JsfPrinter *pr, JsNode *n, JsfComment *c);
void jsf_AddDangling(JsfPrinter *pr, JsNode *n, JsfComment *c);
bool jsf_HandleOwnLine(JsfPrinter *pr, JsfComment *c, JsNode *ast, bool is_last);
bool jsf_HandleEndOfLine(JsfPrinter *pr, JsfComment *c, JsNode *ast, bool is_last);
bool jsf_HandleRemaining(JsfPrinter *pr, JsfComment *c, JsNode *ast, bool is_last);

// Type helpers.
bool jsf_Is(const JsNode *n, JsNodeType t);
bool jsf_IsStringLiteral(const JsNode *n);
bool jsf_IsNumericLiteral(const JsNode *n);
bool jsf_IsRegExpLiteral(const JsNode *n);
bool jsf_IsBooleanLiteral(const JsNode *n);
bool jsf_IsLiteral(const JsNode *n);
bool jsf_IsJsxElement(const JsNode *n);
bool jsf_IsObjectExpression(const JsNode *n);
bool jsf_IsArrayExpression(const JsNode *n);
bool jsf_IsFunctionOrArrow(const JsNode *n);
bool jsf_IsBinaryish(const JsNode *n);
bool jsf_IsSignedNumericLiteral(const JsNode *n);
bool jsf_IsMethod(const JsNode *n);
bool jsf_IsTsKeywordType(const JsNode *n);
bool jsf_IsSimpleType(const JsNode *n);
bool jsf_IsObjectType(const JsNode *n);
bool jsf_IsUnionType(const JsNode *n);
bool jsf_IsBinaryCastExpression(const JsNode *n);
bool jsf_IsConditionalType(const JsNode *n);
bool jsf_IsObjectProperty(const JsNode *n);
int jsf_GetPrecedence(StrView op);
bool jsf_ShouldFlatten(StrView parent_op, StrView node_op);
bool jsf_IsBitwiseOperator(StrView op);
bool jsf_IsLineComment(const JsfComment *c);
bool jsf_IsBlockComment(const JsfComment *c);
bool jsf_IsTypeCastComment(const JsfComment *c);
bool jsf_IsIndentableBlockComment(const JsfComment *c);
bool jsf_IsPrettierIgnoreComment(const JsfComment *c);
StrView jsf_TrimJs(StrView s);  // String.prototype.trim
StrView jsf_PrintNumber(JsfPrinter *pr, StrView raw);  // in the doc arena
StrView jsf_Raw(const JsNode *n);  // getRaw

#ifdef __cplusplus
}
#endif

#endif  // MEP_JS_FORMAT_INTERNAL_H
