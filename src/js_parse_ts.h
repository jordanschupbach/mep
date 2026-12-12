#ifndef MEP_JS_PARSE_TS_H
#define MEP_JS_PARSE_TS_H

// The TypeScript dialect of mep's JavaScript parser
// (JsParseOptions.typescript): the tsp_ functions and jsp_vt_ts, on top of
// the acorn port (jsp_) and its JSX layer (jsxp_), the way acorn-typescript
// sits on acorn. The trees are typescript-estree's (TSTypeAnnotation,
// TSInterfaceDeclaration, ...; see js_parse.h for where each field lives);
// what parses -- and how an ambiguity like `a < b > (c)` or `<T>(x) => x`
// resolves -- follows TypeScript's own parser (src/compiler/parser.ts,
// TypeScript 5.9), which tools/js_parse_ts_check.py checks file by file
// against tsc.
//
//   js_parse_ts.c             tokenizer hooks, speculation, types
//   js_parse_ts_statement.c   declarations, modifiers, classes, modules
//   js_parse_ts_expression.c  expressions, arrow functions, parameters
//
// Speculation. tsc decides several things by parsing ahead and rolling
// back (lookAhead / tryParse). Here that is the parser's recovery snapshot
// plus the error list: tsp_lookAhead always rolls back, tsp_tryParse rolls
// back when the parse throws or gives up (returns NULL).
//
// Errors. tsc's parser accepts a lot that its binder and checker then
// reject (duplicate declarations, strict-mode identifiers, `break` outside
// a loop, modifiers in the wrong place, `1 = 2`, ...). A TS parse reports
// what tsc's parser reports, so acorn's early errors of that kind are
// dropped (raiseRecoverable filters them, the lvalue checks are off, there
// is no strict mode). The messages keep acorn's style ("Unexpected token").

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/defaults.h"
#include "js_parse_parser.h"

#ifdef __cplusplus
extern "C" {
#endif
// (JsNodeList and JsPos carry C++ default initializers: see base/defaults.h.)
MEP_BEGIN_C_STRUCT_RETURNS

/** @brief The TsParser constructor. */
void tsp_init(JsParser *p, const JsParseOptions *options, const uint16_t *input, int inputLen, JsParseResult *out);

// processPragmasIntoFields: tsc's errors for the file's leading `///`
// directives (bad <reference>, two <amd-module> names), which come after
// every syntax error -- js_parse calls it when there was none.
void tsp_tsCheckPragmas(JsParser *p);

// ---- speculation ----
typedef struct TspSave {
    JspSnapshot snap;
    size_t errors;
    int sawErrors;
    bool hasError;
    uint32_t firstErrorOffset;
    bool inDisallowConditionalTypes, inDecorator, inType;
    int inAmbient;
} TspSave;
void tsp_tsSave(JsParser *p, TspSave *s);
void tsp_tsRestore(JsParser *p, const TspSave *s);
/** @brief The TsSave's destructor: releases its snapshot (see JspSnapshot). */
void tsp_tsRelease(JsParser *p, const TspSave *s);
typedef bool (*TspBoolFn)(JsParser *p, void *ctx);
typedef JsNode *(*TspNodeFn)(JsParser *p, void *ctx);
/** @brief lookAhead(f): f(p, ctx) (false if it throws a SyntaxErr), always rolled back. */
bool tsp_lookAhead(JsParser *p, TspBoolFn f, void *ctx);
/** @brief tryParse(f): f(p, ctx) (NULL if it throws a SyntaxErr), rolled back when NULL. */
JsNode *tsp_tryParse(JsParser *p, TspNodeFn f, void *ctx);

// ---- token helpers ----
bool tsp_isWord(const JsParser *p, const char *w);  // type == name && value == w && !containsEsc
bool tsp_isIdentToken(JsParser *p);                 // tsc's isIdentifier()
bool tsp_isIdentOrKeywordToken(const JsParser *p);  // tokenIsIdentifierOrKeyword
bool tsp_isLiteralPropertyNameToken(const JsParser *p);  // identifier/keyword, string, number
bool tsp_isModifierToken(const JsParser *p);        // isModifierKind
bool tsp_isLt(JsParser *p);                         // `<` (re-reads a JSX tag start / `<<`)
bool tsp_isGtStart(const JsParser *p);              // a token starting with `>`
void tsp_expectGt(JsParser *p);                     // `>`, splitting `>>`, `>=`, ...
bool tsp_eatLt(JsParser *p);
void tsp_splitToken(JsParser *p, int len, const JsTokenType *t, const char *val);
void tsp_reReadLtAsRelational(JsParser *p);
bool tsp_hasPrecedingLineBreak(const JsParser *p);
// The next token (one token of lookahead). value lives in p->tmp.
typedef struct TspPeek {
    const JsTokenType *type;  // NULL: reading it threw
    StrView value;
    bool lineBreakBefore;
    bool esc;
    int start;
} TspPeek;
TspPeek tsp_peek(JsParser *p);
bool tsp_peekIs(JsParser *p, const JsTokenType *t);
bool tsp_nextTokenIsIdentOnSameLine(JsParser *p);
bool tsp_nextTokenIsIdentOrKeywordOnSameLine(JsParser *p);
bool tsp_nextTokenCanFollowModifier(JsParser *p);
bool tsp_canFollowModifier(const JsParser *p);
bool tsp_parseAnyContextualModifier(JsParser *p);  // isModifierKind && tryParse(nextTokenCanFollowModifier)
JsNode *tsp_finishAt(JsParser *p, JsNode *n, JsNodeType t, JsNode *endNode);
JsNode *tsp_extendTo(JsParser *p, JsNode *n);  // set n's end to the last token's end

// ---- types (js_parse_ts.c) ----
JsNode *tsp_tsParseType(JsParser *p);
JsNode *tsp_tsParseTypeInContext(JsParser *p, bool disallowConditional);
JsNode *tsp_tsParseTypeAnnotation(JsParser *p);     // at `:` -> TSTypeAnnotation (from the colon)
JsNode *tsp_tsTryParseTypeAnnotation(JsParser *p);  // `:`? -> TSTypeAnnotation or NULL
JsNode *tsp_tsParseReturnType(JsParser *p, bool arrow, bool isType);  // `:` / `=>` T, or NULL
JsNode *tsp_tsWrapAnnotation(JsParser *p, int startPos, JsPos startLoc, JsNode *type);
JsNode *tsp_tsParseTypeOrTypePredicate(JsParser *p);
JsNode *tsp_tsParseUnionOrIntersection(JsParser *p, bool isUnion);
JsNode *tsp_tsParseTypeOperatorOrHigher(JsParser *p);
JsNode *tsp_tsParsePostfixTypeOrHigher(JsParser *p);
JsNode *tsp_tsParseNonArrayType(JsParser *p);
JsNode *tsp_tsParseKeywordType(JsParser *p, JsNodeType t);
JsNode *tsp_tsParseTypeReference(JsParser *p);
JsNode *tsp_tsParseEntityName(JsParser *p, bool allowReservedWords, bool thisExpression);
JsNode *tsp_tsParseTypeQuery(JsParser *p);
JsNode *tsp_tsParseImportType(JsParser *p, int startPos, JsPos startLoc, bool isTypeOf);
JsNode *tsp_tsParseLiteralType(JsParser *p, bool negative);
JsNode *tsp_tsParseTemplateType(JsParser *p);
JsNode *tsp_tsParseTypeLiteralOrMapped(JsParser *p);
JsNode *tsp_tsParseMappedType(JsParser *p);
JsNode *tsp_tsOptionalTupleType(JsParser *p, JsNode *t);
JsNode *tsp_tsJsDocWrap(JsParser *p, JsNodeType t, JsNode *inner, int s, JsPos sl, bool postfix);
JsNode *tsp_tsParseTupleType(JsParser *p);
JsNode *tsp_tsParseTupleElement(JsParser *p);
JsNode *tsp_tsParseParenthesizedType(JsParser *p);
JsNode *tsp_tsParseFunctionOrConstructorType(JsParser *p);
JsNode *tsp_tsParseInferType(JsParser *p);
JsNode *tsp_tsParseThisTypePredicate(JsParser *p, JsNode *thisType);
JsNode *tsp_tsParseAssertsTypePredicate(JsParser *p);
JsNode *tsp_tsParseTypeMember(JsParser *p);
JsNode *tsp_tsParseSignatureMember(JsParser *p, JsNodeType kind, JsNode *node);
JsNode *tsp_tsParseIndexSignature(JsParser *p, JsNode *node);
JsNode *tsp_tsParsePropertyOrMethodSignature(JsParser *p, JsNode *node);
JsNodeVec tsp_tsParseObjectTypeMembers(JsParser *p);
JsNode *tsp_tsParseTypeArguments(JsParser *p);  // at `<` -> TSTypeParameterInstantiation
JsNode *tsp_tsTryParseTypeArguments(JsParser *p);  // isLt() ? tsParseTypeArguments() : NULL
JsNode *tsp_tsParseTypeArgumentsInExpression(JsParser *p);  // tryParse body: NULL unless it can follow
JsNode *tsp_tsTryParseTypeParameters(JsParser *p);  // `<`? -> TSTypeParameterDeclaration or NULL
JsNode *tsp_tsParseTypeParameter(JsParser *p, bool permitModifiers);
bool tsp_tsIsStartOfType(JsParser *p, bool inStartOfParameter);
bool tsp_tsIsStartOfFunctionTypeOrConstructorType(JsParser *p);
bool tsp_tsIsUnambiguouslyStartOfFunctionType(JsParser *p);
bool tsp_tsSkipParameterStart(JsParser *p);
bool tsp_tsIsStartOfMappedType(JsParser *p);
bool tsp_tsIsUnambiguouslyIndexSignature(JsParser *p);
bool tsp_tsIsIndexSignature(JsParser *p);
bool tsp_tsIsTupleElementName(JsParser *p);
bool tsp_tsIsTypeMemberStart(JsParser *p);
JsNode *tsp_tsParsePropertyNameNode(JsParser *p, JsNode *holder);  // fills holder->key and computed
JsNodeVec tsp_tsParseParams(JsParser *p);  // `(` params `)` (functions, signatures, function types)
void tsp_tsParseTypeMemberSemicolon(JsParser *p);

// ---- statements (js_parse_ts_statement.c) ----
JsNode *tsp_tsParseDecorator(JsParser *p);
JsNodeVec tsp_tsParseDecorators(JsParser *p);
bool tsp_tsTryParseModifier(JsParser *p, TspMods *m, bool permitConst, bool stopOnStaticBlock);
void tsp_tsParseModifiers(JsParser *p, TspMods *m, bool allowDecorators, bool permitConst, bool stopOnStaticBlock);
bool tsp_tsIsDeclaration(JsParser *p);
bool tsp_tsIsStartOfDeclaration(JsParser *p);  // lookAhead(tsIsDeclaration)
JsNode *tsp_tsParseDeclaration(JsParser *p, JspSvVec *exports);
JsNode *tsp_tsParseDeclarationWorker(JsParser *p, TspMods *m, int innerStart, JsPos innerLoc);
JsNode *tsp_tsParseInterface(JsParser *p, JsNode *node);
JsNode *tsp_tsParseTypeAlias(JsParser *p, JsNode *node);
JsNode *tsp_tsParseEnum(JsParser *p, JsNode *node, bool isConst);
JsNode *tsp_tsParseModule(JsParser *p, JsNode *node);
JsNode *tsp_tsParseModuleOrNamespace(JsParser *p, JsNode *node, bool nested);
JsNode *tsp_tsParseModuleBlock(JsParser *p);
JsNode *tsp_tsParseImportDeclaration(JsParser *p, JsNode *node);
JsNode *tsp_tsParseImportEquals(JsParser *p, JsNode *node, JsNode *id, bool isTypeOnly);
JsNode *tsp_tsParseExportDeclaration(JsParser *p, JsNode *node, JspSvVec *exports);
JsNode *tsp_tsParseExportAssignment(JsParser *p, JsNode *node);
JsNode *tsp_tsParseHeritageExpression(JsParser *p, JsNodeType t);
JsNode *tsp_tsParseClassTs(JsParser *p, JsNode *node, bool isStatement, TspMods *mods);
JsNode *tsp_tsParseClassMember(JsParser *p, bool hasSuper);
JsNode *tsp_tsParseClassMethodTs(JsParser *p, JsNode *method, bool isGenerator, bool isAsync, bool allowsDirectSuper);
JsNode *tsp_tsParseFunctionTs(JsParser *p, JsNode *node, bool statement, bool isAsync, bool nullableId, bool declare);
JsNode *tsp_tsParseModuleExportName(JsParser *p);
JsNode *tsp_tsParseImportOrExportSpecifier(JsParser *p, bool isImport);

// overrides
JsNode *tsp_parseStatement(JsParser *p, const char *context, bool topLevel, JspSvVec *exports);
JsNode *tsp_parseFunction(JsParser *p, JsNode *node, int statement, bool allowExpressionBody, bool isAsync,
                          JspForInit forInit);
void tsp_parseFunctionParams(JsParser *p, JsNode *node);
JsNode *tsp_parseClass(JsParser *p, JsNode *node, int isStatement);
JsNode *tsp_parseVar(JsParser *p, JsNode *node, bool isFor, StrView kind, bool allowMissingInitializer);
void tsp_parseVarId(JsParser *p, JsNode *decl, StrView kind);
JsNode *tsp_parseCatchClauseParam(JsParser *p);
JsNode *tsp_parseBreakContinueStatement(JsParser *p, JsNode *node, const char *keyword);
JsNode *tsp_parseLabeledStatement(JsParser *p, JsNode *node, StrView maybeName, JsNode *expr, const char *context);
JsNode *tsp_parseImport(JsParser *p, JsNode *node);
JsNode *tsp_parseExport(JsParser *p, JsNode *node, JspSvVec *exports);

// ---- expressions (js_parse_ts_expression.c) ----
JsNode *tsp_parseMaybeAssign(JsParser *p, JspForInit forInit, JspDestructuringErrors *r, bool afterLeftParseParenItem);
JsNode *tsp_parseMaybeConditional(JsParser *p, JspForInit forInit, JspDestructuringErrors *r);
JsNode *tsp_parseExprOp(JsParser *p, JsNode *left, int leftStartPos, JsPos leftStartLoc, int minPrec,
                        JspForInit forInit);
JsNode *tsp_parseMaybeUnary(JsParser *p, JspDestructuringErrors *r, bool sawUnary, bool incDec, JspForInit forInit);
JsNode *tsp_parseSubscript(JsParser *p, JsNode *base, int startPos, JsPos startLoc, bool noCalls,
                           bool maybeAsyncArrow, bool optionalChained, JspForInit forInit);
JsNode *tsp_parseExprAtom(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew);
JsNode *tsp_parseNew(JsParser *p);
JsNode *tsp_parseParenItem(JsParser *p, JsNode *item);
void tsp_parsePropertyValue(JsParser *p, JsNode *prop, bool isPattern, bool isGenerator, bool isAsync, int startPos,
                            JsPos startLoc, JspDestructuringErrors *r, bool containsEsc);
JsNode *tsp_parseMethod(JsParser *p, bool isGenerator, bool isAsync, bool allowDirectSuper);
JsNode *tsp_toAssignable(JsParser *p, JsNode *node, bool isBinding, JspDestructuringErrors *r);
void tsp_toAssignableList(JsParser *p, JsNode **items, size_t n, bool isBinding);
void tsp_checkLValSimple(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes);
void tsp_checkLValPattern(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes);
void tsp_checkLValInnerPattern(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes);
JsNode *tsp_parseBindingAtom(JsParser *p);
JsNodeVec tsp_parseBindingList(JsParser *p, const JsTokenType *close, bool allowEmpty, bool allowTrailingComma,
                               bool allowModifiers);
JsNode *tsp_parseAssignableListItem(JsParser *p, bool allowModifiers);
JsNode *tsp_parseBindingListItem(JsParser *p, JsNode *param);
void tsp_checkUnreserved(JsParser *p, JsNode *ref);
void tsp_raiseRecoverable(JsParser *p, int at, StrView message);
void tsp_checkPatternErrors(JsParser *p, JspDestructuringErrors *r, bool isAssign);
bool tsp_checkExpressionErrors(JsParser *p, JspDestructuringErrors *r, bool andThrow);
void tsp_checkYieldAwaitInDefaultParams(JsParser *p);
JsNode *tsp_parseYield(JsParser *p, JspForInit forInit);
bool tsp_shouldParseArrow(JsParser *p, JsNodeVec *exprList);
bool tsp_shouldParseAsyncArrow(JsParser *p);
JsNode *tsp_parseForIn(JsParser *p, JsNode *node, JsNode *init);
bool tsp_tsHeritageElementStarts(JsParser *p);
JsNode *tsp_parseExpressionStatement(JsParser *p, JsNode *node, JsNode *expr);
JsNode *tsp_parseThrowStatement(JsParser *p, JsNode *node);
bool tsp_tsNextIsUsingBinding(JsParser *p, bool disallowOf);
JsNode *tsp_parseForStatement(JsParser *p, JsNode *node);
JsNode *tsp_parseProperty(JsParser *p, bool isPattern, JspDestructuringErrors *r);
JsNode *tsp_parsePropertyName(JsParser *p, JsNode *prop);
JsNode *tsp_parseExprImport(JsParser *p, bool forNew);
bool tsp_tsInAwaitContext(JsParser *p);
JsNode *tsp_tsParseModuleSpecifier(JsParser *p);  // a string, or (for the checker to reject) any expression
JsNodeList tsp_tsParseImportAttributes(JsParser *p);  // `with { ... }` / `assert { ... }`, or none

JsNode *tsp_tsTryParseArrow(JsParser *p, JspForInit forInit, bool allowReturnType);
int tsp_tsIsParenthesizedArrow(JsParser *p);  // 1 true, 0 false, 2 unknown
// parseParenthesizedArrowFunctionExpression. Speculative (allowAmbiguity
// false): *gaveUp when it is not an arrow function; *committed once the
// head is known to be one (an error after that is the arrow's).
JsNode *tsp_tsParseParenArrow(JsParser *p, bool allowAmbiguity, bool allowReturnType, JspForInit forInit,
                              bool *gaveUp, bool *committed);
JsNodeVec tsp_tsParseParamList(JsParser *p, const JsTokenType *close, bool speculative, bool *gaveUp);
JsNode *tsp_tsParseParam(JsParser *p, bool speculative, bool *gaveUp);
void tsp_tsBlockContext(JsParser *p);  // a body's `{` read as an expression brace: make it a block
JsNode *tsp_tsParseTypeAssertion(JsParser *p, JspForInit forInit);
bool tsp_tsCanFollowTypeArgumentsInExpression(JsParser *p);
bool tsp_tsIsStartOfExpression(JsParser *p);
bool tsp_tsIsBinaryOperator(JsParser *p);
JsNode *tsp_tsParseDecoratedClassExpression(JsParser *p);

// ---- tokenizer ----
void tsp_readToken(JsParser *p, int code);
void tsp_getTokenFromCode(JsParser *p, int code);
void tsp_updateContext(JsParser *p, const JsTokenType *prevType);
JsNode *tsp_jsx_parseAttributeValue(JsParser *p);
JsNode *tsp_jsx_parseExpressionContainer(JsParser *p);
JsNode *tsp_jsx_parseOpeningElementAt(JsParser *p, int startPos, JsPos startLoc);

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}
#endif

#endif  // MEP_JS_PARSE_TS_H
