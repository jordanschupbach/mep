#ifndef MEP_JS_PARSE_PARSER_H
#define MEP_JS_PARSE_PARSER_H

// JsParser: the port of acorn 8.15.0's Parser (tokenizer, token contexts,
// statement/expression/lval parsing, scopes, the RegExp validator) and the
// JSX layer, the port of acorn-jsx 5.3.2. Function names are acorn's
// method names (jsp_parseStatement is Parser.prototype.parseStatement), so
// a line of acorn and its port can be read side by side.
//
// Internally everything is in UTF-16 code units, like acorn's `input`
// string: positions (pos, start, end, ustart/uend) are UTF-16 offsets;
// finishNode also fills the byte offsets. Token values and node strings are
// WTF-8 (Str / StrView).
//
// Extension. The methods acorn plugins override are called through a table
// of function pointers, p->vt (JspVt below; JSP_V(p, name)(p, ...)). There
// are three tables: jsp_vt_base (acorn), jsp_vt_jsx (acorn-jsx: readToken,
// updateContext, parseExprAtom as acorn-jsx overrides them -- jsxp_*) and
// jsp_vt_ts (js_parse_ts.h, tsp_*: TypeScript on top of the JSX layer,
// overriding the way acorn-typescript overrides acorn: parseStatement for
// interfaces and enums, parseExprOp for `as` and `satisfies`, ...). One
// struct holds the state of all three; the TS fields are unused otherwise.
//
// Naming: Parser::foo is jsp_foo, JsxParser::foo jsxp_foo, TsParser::foo
// tsp_foo, all taking the JsParser first. A call through the table is
// JSP_V(p, foo)(p, ...); a call to one class's own version (C++'s
// `Parser::foo(...)`) is the function itself.
//
// Errors. acorn throws its SyntaxError; here jsp_raise longjmps to the
// innermost jsp_try (setjmp/longjmp is the C form of the C++ original's
// exceptions: a parse error can come from any depth, and both the error
// recovery and TypeScript's speculative parsing catch it). Like C++
// unwinding, a throw first runs the JspUnwind handlers registered since
// that jsp_try (DepthGuard, saved-flag restores), innermost first. Nothing
// a frame allocates may be lost to a throw: node lists grow in the result
// arena, other temporaries in p->tmp (freed with the parser) or in
// parser-owned buffers, snapshot copies on the snapshot stacks (which a
// catching jsp_try truncates).

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/defaults.h"
#include "base/mem.h"
#include "base/str.h"
#include "js_parse.h"

#ifdef __cplusplus
extern "C" {
#endif
// (JsNodeList and JsPos carry C++ default initializers: see base/defaults.h.)
MEP_BEGIN_C_STRUCT_RETURNS

typedef struct JsParser JsParser;

bool js_is_identifier_start(int code, bool astral);
bool js_is_identifier_char(int code, bool astral);

// ---------------------------------------------------------------- UTF-16 / WTF-8

typedef struct JspU16View {
    const uint16_t *ptr;
    size_t len;
} JspU16View;

// A growable UTF-16 buffer (heap; parser-owned ones only -- see "Errors").
typedef struct JspU16Buf {
    uint16_t *items;
    size_t len, cap;
} JspU16Buf;

void jsp_u16_push(JspU16Buf *b, uint16_t c);
void jsp_u16_append(JspU16Buf *b, JspU16View v);
JspU16View jsp_u16_view(const JspU16Buf *b);
/** @brief `v` == the ASCII string `ascii` (a C++ u"..." literal comparison). */
bool jsp_u16_eq_ascii(JspU16View v, const char *ascii);

int js_xhtml_entity_code(JspU16View name);  // -1 if not an entity

void jsp_append_wtf8(Str *out, uint32_t cp);
/** @brief Appends `s` as WTF-8 (pairs joined, lone surrogates kept as 3-byte sequences). */
void jsp_to_wtf8(Str *out, JspU16View s);
bool jsp_has_lone_surrogate(StrView wtf8);

// ---------------------------------------------------------------- token types

typedef struct JsTokenType {
    const char *label;
    const char *keyword;  // NULL unless a keyword token
    bool beforeExpr;
    bool startsExpr;
    bool isLoop;
    bool isAssign;
    bool prefix;
    bool postfix;
    int binop;  // -1: not a binary operator
} JsTokenType;

// acorn's `tt` (tt.name is jt_name; keywords keep acorn's leading
// underscore: tt._break is jt__break).
extern const JsTokenType jt_num, jt_regexp, jt_string, jt_name, jt_privateId, jt_eof;
extern const JsTokenType jt_bracketL, jt_bracketR, jt_braceL, jt_braceR, jt_parenL, jt_parenR, jt_comma, jt_semi,
    jt_colon, jt_dot, jt_question, jt_questionDot, jt_arrow, jt_template_, jt_invalidTemplate, jt_ellipsis,
    jt_backQuote, jt_dollarBraceL;
extern const JsTokenType jt_eq, jt_assign, jt_incDec, jt_prefix, jt_logicalOR, jt_logicalAND, jt_bitwiseOR,
    jt_bitwiseXOR, jt_bitwiseAND, jt_equality, jt_relational, jt_bitShift, jt_plusMin, jt_modulo, jt_star, jt_slash,
    jt_starstar, jt_coalesce;
extern const JsTokenType jt__break, jt__case, jt__catch, jt__continue, jt__debugger, jt__default, jt__do, jt__else,
    jt__finally_, jt__for, jt__function, jt__if, jt__return, jt__switch, jt__throw, jt__try_, jt__var, jt__const,
    jt__while, jt__with, jt__new, jt__this, jt__super, jt__class, jt__extends, jt__export, jt__import, jt__null,
    jt__true, jt__false, jt__in, jt__instanceof, jt__typeof, jt__void, jt__delete;
// acorn-jsx
extern const JsTokenType jt_jsxName, jt_jsxText, jt_jsxTagStart, jt_jsxTagEnd;
// TypeScript: `@` (decorators)
extern const JsTokenType jt_at;
/** @brief The keyword token type for a word, or NULL (tt::Keyword). */
const JsTokenType *jt_keyword(StrView word);

typedef struct JsTokContext {
    const char *token;
    bool isExpr;
    bool preserveSpace;
    bool overrideTemplate;  // q_tmpl: the context's override reads a template token
    bool generator;
} JsTokContext;

// acorn's `types` (tc.b_stat is jc_b_stat)
extern const JsTokContext jc_b_stat, jc_b_expr, jc_b_tmpl, jc_p_stat, jc_p_expr, jc_q_tmpl, jc_f_stat, jc_f_expr,
    jc_f_expr_gen, jc_f_gen;
extern const JsTokContext jc_j_oTag, jc_j_cTag, jc_j_expr;  // acorn-jsx

// ---------------------------------------------------------------- errors

// acorn's SyntaxError (SyntaxErr). The message is a string literal or lives
// in p->tmp, so a copy stays valid for the whole parse.
typedef struct JspErr {
    StrView message;
    int pos;
    int raisedAt;
} JspErr;

// What was thrown. SyntaxErr is the parse error; the other two are the
// tokenizer's and the RegExp validator's private signals.
enum {
    JSP_EXC_SYNTAX = 1,            // SyntaxErr
    JSP_EXC_INVALID_TEMPLATE = 2,  // the tokenizer's InvalidTemplateEscape
    JSP_EXC_REGEXP_ABORT = 4,      // RegexpParser::Abort
    JSP_EXC_ALL = 7,               // catch (...)
};

// A handler a throw runs on its way out (a C++ destructor or a
// `catch (...) { restore; throw; }`). Embed it first in a struct holding
// what it needs; push it where the C++ object was constructed (or its try
// began) and pop it, on the normal path, where that ended.
typedef struct JspUnwind JspUnwind;
struct JspUnwind {
    JspUnwind *prev;
    void (*fn)(JsParser *p, JspUnwind *self);
};
void jsp_unwind_push(JsParser *p, JspUnwind *u, void (*fn)(JsParser *p, JspUnwind *self));
/** @brief Unregisters `u` (the innermost handler) without running it. */
void jsp_unwind_pop(JsParser *p, JspUnwind *u);

// A jsp_try in progress (the innermost is p->try_top).
typedef struct JspTry JspTry;
struct JspTry {
    jmp_buf jb;
    JspTry *prev;
    JspUnwind *unwind;  // p->unwind_top at entry
    size_t snap_ctx_len, snap_labels_len, snap_chars_len;
};

/** @brief `throw` of an exception of `kind` (JSP_EXC_*) carrying `e`. Runs
 *  the unwind handlers, then jumps to the innermost jsp_try. */
// An intended switch fall-through (clang's -Wimplicit-fallthrough wants the
// attribute; GCC accepts a comment too).
#if defined(__GNUC__) || defined(__clang__)
#define JSP_FALLTHROUGH __attribute__((fallthrough))
#else
#define JSP_FALLTHROUGH ((void)0)
#endif

#if defined(__GNUC__) || defined(__clang__)
#define JSP_NORETURN __attribute__((noreturn))
#else
#define JSP_NORETURN _Noreturn
#endif
JSP_NORETURN void jsp_throw(JsParser *p, int kind, const JspErr *e);
/** @brief Parser::raise: throw SyntaxErr{message, pos, p->pos}. */
JSP_NORETURN void jsp_raise(JsParser *p, int pos, StrView message);
/** @brief jsp_raise with a printf-formatted message (in p->tmp). For numbers
 *  and literal text only: a name may hold a NUL, so splice names in with
 *  jsp_cat instead. */
JSP_NORETURN void jsp_raisef(JsParser *p, int pos, const char *fmt, ...) MEP_PRINTF(3, 4);
/** @brief Parser::unexpected(pos); pos -1: p->start. */
JSP_NORETURN void jsp_unexpected(JsParser *p, int pos);

typedef void (*JspTryFn)(JsParser *p, void *ctx);
/** @brief try { fn(p, ctx); } catch (an exception whose kind is in `kinds`).
 *  True when fn returned; false when it threw such an exception -- then
 *  *caught (if non-NULL) is its error and *caught_kind (if non-NULL) its
 *  kind, the snapshot stacks are back at their length at entry, and the
 *  handlers registered inside have run. Exceptions of other kinds go on
 *  to the next jsp_try out. To rethrow (`throw;`): jsp_throw(p, kind, &caught). */
bool jsp_try(JsParser *p, int kinds, JspTryFn fn, void *ctx, JspErr *caught, int *caught_kind);

// Parser::recordError.
void jsp_recordError(JsParser *p, const JspErr *e);
/** @brief Drops recorded errors past the first `n` (TsParser's out.errors.resize). */
void jsp_errors_truncate(JsParser *p, size_t n);

// ---------------------------------------------------------------- temporaries

// A node vector (std::vector<Node*>): grows in the result arena, so a
// throw cannot leak it. Zero-initialise ({0} / JSP_NVEC_INIT).
typedef struct JsNodeVec {
    JsNode **items;
    size_t len, cap;
} JsNodeVec;
#define JSP_NVEC_INIT {NULL, 0, 0}
void jsp_nvec_push(JsParser *p, JsNodeVec *v, JsNode *n);
/** @brief Arena::List: a copy of `v` in the arena ({NULL, 0} when empty). */
JsNodeList jsp_list(JsParser *p, const JsNodeVec *v);

// A StrView vector (std::vector<std::string> / <std::string_view> of
// names): grows in p->tmp.
typedef struct JspSvVec {
    StrView *items;
    size_t len, cap;
} JspSvVec;
#define JSP_SVVEC_INIT {NULL, 0, 0}
void jsp_svvec_push(JsParser *p, JspSvVec *v, StrView s);
bool jsp_svvec_contains(const JspSvVec *v, StrView s);

/** @brief Arena::Str: a copy of `s` in the result arena ({NULL, 0} when empty). */
StrView jsp_str(JsParser *p, StrView s);
/** @brief A copy of `s` in p->tmp (valid for the whole parse). */
StrView jsp_tmp_str(JsParser *p, StrView s);
/** @brief The concatenation of `n` StrView arguments, in p->tmp. */
StrView jsp_cat(JsParser *p, int n, ...);
/** @brief A printf-formatted string in p->tmp. */
StrView jsp_tmp_printf(JsParser *p, const char *fmt, ...) MEP_PRINTF(2, 3);
/** @brief Parser::sliceStr: input[a, b) (clamped) as WTF-8, in p->tmp. */
StrView jsp_sliceStr(JsParser *p, int a, int b);
/** @brief Parser::slice: input[a, b), clamped. */
JspU16View jsp_slice(const JsParser *p, int a, int b);

// ---------------------------------------------------------------- parser state

// Scope flags and binding kinds (acorn's SCOPE_* / BIND_*).
enum {
    SCOPE_TOP = 1,
    SCOPE_FUNCTION = 2,
    SCOPE_ASYNC = 4,
    SCOPE_GENERATOR = 8,
    SCOPE_ARROW = 16,
    SCOPE_SIMPLE_CATCH = 32,
    SCOPE_SUPER = 64,
    SCOPE_DIRECT_SUPER = 128,
    SCOPE_CLASS_STATIC_BLOCK = 256,
    SCOPE_CLASS_FIELD_INIT = 512,
    SCOPE_VAR = SCOPE_TOP | SCOPE_FUNCTION | SCOPE_CLASS_STATIC_BLOCK,
};
enum { BIND_NONE = 0, BIND_VAR = 1, BIND_LEXICAL = 2, BIND_FUNCTION = 3, BIND_SIMPLE_CATCH = 4, BIND_OUTSIDE = 5 };
enum { FUNC_STATEMENT = 1, FUNC_HANGING_STATEMENT = 2, FUNC_NULLABLE_ID = 4 };

typedef ARRAY(StrView) JspNameArray;

// acorn's Scope. The name arrays are heap; jsp_exitScope (and a snapshot
// restore popping scopes) frees them.
typedef struct JspScope {
    int flags;
    JspNameArray var, lexical, functions;
} JspScope;

typedef struct JspLabel {
    StrView name;
    int kind;  // 0: none (null), 1: loop, 2: switch
    int statementStart;
} JspLabel;

typedef struct JspDestructuringErrors {
    int shorthandAssign;
    int trailingComma;
    int parenthesizedAssign;
    int parenthesizedBind;
    int doubleProto;
} JspDestructuringErrors;
#define JSP_DESTRUCTURING_INIT {-1, -1, -1, -1, -1}

typedef struct JspPrivateDecl {
    StrView name;
    StrView kind;  // "true"/"iget"/...
} JspPrivateDecl;

// acorn's privateNameStack entry; heap arrays, freed by jsp_exitClassBody
// (and a snapshot restore popping entries).
typedef struct JspPrivateNameScope {
    ARRAY(JspPrivateDecl) declared;
    ARRAY(JsNode *) used;
} JspPrivateNameScope;

// forInit in acorn is false / true / "await".
typedef enum JspForInit { JSP_FORINIT_NO, JSP_FORINIT_YES, JSP_FORINIT_AWAIT } JspForInit;

typedef struct JspUndefinedExport {
    StrView name;
    JsNode *node;
} JspUndefinedExport;

// Parser::PropHash (checkPropClash). Entries grow in p->tmp.
typedef struct JspPropHashEntry {
    StrView name;
    bool init, get, set;
} JspPropHashEntry;
typedef struct JspPropHash {
    bool proto;
    JspPropHashEntry *entries;
    size_t len, cap;
} JspPropHash;

// Parser::Snapshot (error recovery; TypeScript speculation). The context
// stack, labels and token value are copied onto the parser's snapshot
// stacks at [*_base, *_base + *_len); jsp_releaseSnapshot pops them again.
// Release snapshots in reverse order of taking them; a catching jsp_try
// releases the ones taken inside it.
typedef struct JspSnapshot {
    size_t scopeDepth;
    size_t ctx_base, ctx_len;
    size_t labels_base, labels_len;
    size_t privateDepth;
    bool strict;
    int yieldPos, awaitPos, awaitIdentPos;
    int potentialArrowAt;
    bool potentialArrowInForAwait;
    bool inTemplateElement;
    int depth;
    // token state at the snapshot
    int pos, lineStart, curLine, start, end, lastTokStart, lastTokEnd;
    JsPos startLoc, endLoc, lastTokStartLoc, lastTokEndLoc;
    const JsTokenType *type;
    size_t value_base, value_len;
    bool exprAllowed;
    bool containsEsc;
    size_t commentCount, tokenCount;
} JspSnapshot;

// TsParser::Mods (js_parse_ts_statement.c): what a declaration's
// modifiers and decorators said.
typedef struct TspMods {
    JsNodeVec decorators;
    int start;  // first modifier or decorator (-1)
    JsPos startLoc;
    int afterDecorators;  // start of the first modifier after leading decorators (-1)
    JsPos afterDecoratorsLoc;
    bool exp, def, decl, abstract_, async_, const_;
    bool static_, readonly_, override_, accessor_, in_, out_;
    StrView access;
    int count;  // modifiers (not decorators)
    int exportPos;  // -1
    JsPos exportLoc;
    int innerStart;  // first modifier after `export` / `export default` (-1)
    JsPos innerLoc;
} TspMods;
/** @brief A Mods as the C++ default member initializers made it. */
void tsp_mods_init(TspMods *m);

typedef struct JspVt JspVt;

struct JsParser {
    const JspVt *vt;

    // ---- options ----
    int ecmaVersion;
    uint8_t sourceType;  // JsSourceType
    bool allowReserved;
    bool allowHashBang;
    bool allowReturnOutsideFunction;
    bool allowImportExportEverywhere;
    bool allowAwaitOutsideFunction;
    bool allowSuperOutsideMethod;
    bool checkPrivateFields;
    bool preserveParens;
    bool recover;
    bool collectTokens;
    int maxDepth;
    int keywordSet;  // which keyword list: 5, 6 or 50 ("5module")
    JspNameArray reservedWords, reservedWordsStrict, reservedWordsStrictBind;

    Arena *arena;         // the result's: nodes, strings, node lists
    Arena tmp;            // temporaries, freed by jsp_destroy
    JsParseResult *out;
    const uint16_t *input;
    int inputLen;

    // ---- tokenizer state ----
    bool containsEsc;
    int pos, lineStart, curLine;
    const JsTokenType *type;
    Str value;                 // WTF-8: names, strings, templates, operators, keywords
    bool valueIsNull;          // number tokens' bigint failed / regex: never
    double numValue;           // num tokens
    bool numIsBigInt;          // num tokens: value is a BigInt (bigintValue is its decimal string)
    Str bigintValue;
    Str regexPattern, regexFlags;  // regexp tokens
    int start, end;
    JsPos startLoc, endLoc;
    int lastTokStart, lastTokEnd;
    JsPos lastTokStartLoc, lastTokEndLoc;
    ARRAY(const JsTokContext *) context;
    bool exprAllowed;
    bool inModule;
    bool strict;
    int potentialArrowAt;
    bool potentialArrowInForAwait;
    int yieldPos, awaitPos, awaitIdentPos;
    ARRAY(JspLabel) labels;
    ARRAY(JspUndefinedExport) undefinedExports;
    ARRAY(JspScope) scopeStack;
    ARRAY(JspPrivateNameScope) privateNameStack;
    bool inTemplateElement;
    // TypeScript: never enter strict mode ("use strict" directives and class
    // bodies leave it off; tsc's parser has no strict-mode errors).
    bool neverStrict;
    // TypeScript: no RegExp pattern/flag validation (tsc's checker does it).
    bool skipRegExpValidation;
    int depth;
    int sawErrors;  // errors recorded so far (recovery)
    bool quietRecoverable;  // resync's token scan: drop recoverable errors

    // ---- tokenizer scratch (parser-owned, so a throw cannot leak them) ----
    JspU16Buf buf16[3];
    Str buf8[2];

    // ---- exceptions ----
    JspTry *try_top;
    JspUnwind *unwind_top;
    int exc_kind;     // the exception in flight
    JspErr exc;
    // snapshot stacks (JspSnapshot)
    ARRAY(const JsTokContext *) snap_ctx;
    ARRAY(JspLabel) snap_labels;
    Str snap_chars;

    // ---- TypeScript (TsParser; js_parse_ts.h) ----
    // tsc's reparseTopLevelAwait: js_parse parses a module file again with
    // the top level an await context when the first parse met `await` there.
    bool topLevelAwait;
    bool sawTopLevelAwait;
    bool tsx;  // JSX on (a .tsx file)
    bool dts;  // a declaration file
    // context (tsc's contextFlags that matter to the parse)
    bool inDisallowConditionalTypes;
    bool inDecorator;  // `@a.b[c]`: no element access
    bool inType;       // parsing a type (for token re-reads)
    int inAmbient;     // inside `declare` / a .d.ts
    bool pendingNoArrowReturnType;  // parseMaybeAssign's allowReturnTypeInArrowFunction (false)
    bool curAllowArrowReturnType;
    ARRAY(int) tsNotArrowAt;  // tsc's notParenthesizedArrow
};

#define JSP_V(p, name) ((p)->vt->name)

// The methods acorn plugins override (the C++ virtuals), in the C++
// declaration order. Default arguments are explicit in C.
struct JspVt {
    void (*raiseRecoverable)(JsParser *p, int at, StrView message);
    void (*checkPatternErrors)(JsParser *p, JspDestructuringErrors *r, bool isAssign);
    bool (*checkExpressionErrors)(JsParser *p, JspDestructuringErrors *r, bool andThrow);
    void (*checkYieldAwaitInDefaultParams)(JsParser *p);
    // tokenizer
    void (*next)(JsParser *p, bool ignoreEscapeSequenceInKeyword);
    void (*nextToken)(JsParser *p);
    void (*readToken)(JsParser *p, int code);
    void (*getTokenFromCode)(JsParser *p, int code);
    void (*updateContext)(JsParser *p, const JsTokenType *prevType);
    // statements
    JsNode *(*parseStatement)(JsParser *p, const char *context, bool topLevel, JspSvVec *exports);
    JsNode *(*parseBreakContinueStatement)(JsParser *p, JsNode *node, const char *keyword);
    JsNode *(*parseDebuggerStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseDoStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseForStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseForAfterInit)(JsParser *p, JsNode *node, JsNode *init, int awaitAt);
    JsNode *(*parseFunctionStatement)(JsParser *p, JsNode *node, bool isAsync, bool declarationPosition);
    JsNode *(*parseIfStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseReturnStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseSwitchStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseThrowStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseCatchClauseParam)(JsParser *p);
    JsNode *(*parseTryStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseVarStatement)(JsParser *p, JsNode *node, StrView kind, bool allowMissingInitializer);
    JsNode *(*parseWhileStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseWithStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseEmptyStatement)(JsParser *p, JsNode *node);
    JsNode *(*parseLabeledStatement)(JsParser *p, JsNode *node, StrView maybeName, JsNode *expr, const char *context);
    JsNode *(*parseExpressionStatement)(JsParser *p, JsNode *node, JsNode *expr);
    JsNode *(*parseBlock)(JsParser *p, bool createNewLexicalScope, JsNode *node, bool exitStrict);
    JsNode *(*parseFor)(JsParser *p, JsNode *node, JsNode *init);
    JsNode *(*parseForIn)(JsParser *p, JsNode *node, JsNode *init);
    JsNode *(*parseVar)(JsParser *p, JsNode *node, bool isFor, StrView kind, bool allowMissingInitializer);
    void (*parseVarId)(JsParser *p, JsNode *decl, StrView kind);
    JsNode *(*parseFunction)(JsParser *p, JsNode *node, int statement, bool allowExpressionBody, bool isAsync,
                             JspForInit forInit);
    void (*parseFunctionParams)(JsParser *p, JsNode *node);
    JsNode *(*parseClass)(JsParser *p, JsNode *node, int isStatement);  // 0 false, 1 true, 2 "nullableID"
    JsNode *(*parseClassElement)(JsParser *p, bool constructorAllowsSuper);
    bool (*isClassElementNameStart)(JsParser *p);
    void (*parseClassElementName)(JsParser *p, JsNode *element);
    JsNode *(*parseClassMethod)(JsParser *p, JsNode *method, bool isGenerator, bool isAsync, bool allowsDirectSuper);
    JsNode *(*parseClassField)(JsParser *p, JsNode *field);
    JsNode *(*parseClassStaticBlock)(JsParser *p, JsNode *node);
    void (*parseClassId)(JsParser *p, JsNode *node, int isStatement);
    void (*parseClassSuper)(JsParser *p, JsNode *node);
    JsNode *(*parseExportAllDeclaration)(JsParser *p, JsNode *node, JspSvVec *exports);
    JsNode *(*parseExport)(JsParser *p, JsNode *node, JspSvVec *exports);
    JsNode *(*parseExportDeclaration)(JsParser *p, JsNode *node);
    JsNode *(*parseExportDefaultDeclaration)(JsParser *p);
    bool (*shouldParseExportStatement)(JsParser *p);
    JsNode *(*parseExportSpecifier)(JsParser *p, JspSvVec *exports);
    JsNode *(*parseImport)(JsParser *p, JsNode *node);
    JsNode *(*parseImportSpecifier)(JsParser *p);
    JsNode *(*parseImportDefaultSpecifier)(JsParser *p);
    JsNode *(*parseImportNamespaceSpecifier)(JsParser *p);
    JsNode *(*parseImportAttribute)(JsParser *p);
    JsNode *(*parseModuleExportName)(JsParser *p);
    // lval
    JsNode *(*toAssignable)(JsParser *p, JsNode *node, bool isBinding, JspDestructuringErrors *r);
    void (*toAssignableList)(JsParser *p, JsNode **items, size_t n, bool isBinding);
    JsNode *(*parseSpread)(JsParser *p, JspDestructuringErrors *r);
    JsNode *(*parseRestBinding)(JsParser *p);
    JsNode *(*parseBindingAtom)(JsParser *p);
    JsNodeVec (*parseBindingList)(JsParser *p, const JsTokenType *close, bool allowEmpty, bool allowTrailingComma,
                                  bool allowModifiers);
    JsNode *(*parseAssignableListItem)(JsParser *p, bool allowModifiers);
    JsNode *(*parseBindingListItem)(JsParser *p, JsNode *param);
    JsNode *(*parseMaybeDefault)(JsParser *p, int startPos, JsPos startLoc, JsNode *left);
    void (*checkLValSimple)(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes);
    void (*checkLValPattern)(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes);
    void (*checkLValInnerPattern)(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes);
    // expressions
    JsNode *(*parseExpression)(JsParser *p, JspForInit forInit, JspDestructuringErrors *r);
    // afterLeftParseParenItem: acorn's parseParenItem callback (the only one acorn passes)
    JsNode *(*parseMaybeAssign)(JsParser *p, JspForInit forInit, JspDestructuringErrors *r,
                                bool afterLeftParseParenItem);
    JsNode *(*parseMaybeConditional)(JsParser *p, JspForInit forInit, JspDestructuringErrors *r);
    JsNode *(*parseExprOps)(JsParser *p, JspForInit forInit, JspDestructuringErrors *r);
    JsNode *(*parseExprOp)(JsParser *p, JsNode *left, int leftStartPos, JsPos leftStartLoc, int minPrec,
                           JspForInit forInit);
    JsNode *(*parseMaybeUnary)(JsParser *p, JspDestructuringErrors *r, bool sawUnary, bool incDec, JspForInit forInit);
    JsNode *(*parseExprSubscripts)(JsParser *p, JspDestructuringErrors *r, JspForInit forInit);
    JsNode *(*parseSubscripts)(JsParser *p, JsNode *base, int startPos, JsPos startLoc, bool noCalls,
                               JspForInit forInit);
    bool (*shouldParseAsyncArrow)(JsParser *p);
    JsNode *(*parseSubscriptAsyncArrow)(JsParser *p, int startPos, JsPos startLoc, JsNodeVec *exprList,
                                        JspForInit forInit);
    JsNode *(*parseSubscript)(JsParser *p, JsNode *base, int startPos, JsPos startLoc, bool noCalls,
                              bool maybeAsyncArrow, bool optionalChained, JspForInit forInit);
    JsNode *(*parseExprAtom)(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew);
    JsNode *(*parseExprAtomDefault)(JsParser *p);
    JsNode *(*parseExprImport)(JsParser *p, bool forNew);
    JsNode *(*parseDynamicImport)(JsParser *p, JsNode *node);
    JsNode *(*parseImportMeta)(JsParser *p, JsNode *node);
    JsNode *(*parseLiteral)(JsParser *p);
    JsNode *(*parseParenExpression)(JsParser *p);
    bool (*shouldParseArrow)(JsParser *p, JsNodeVec *exprList);
    JsNode *(*parseParenAndDistinguishExpression)(JsParser *p, bool canBeArrow, JspForInit forInit);
    JsNode *(*parseParenItem)(JsParser *p, JsNode *item);
    JsNode *(*parseParenArrowList)(JsParser *p, int startPos, JsPos startLoc, JsNodeVec *exprList,
                                   JspForInit forInit);
    JsNode *(*parseNew)(JsParser *p);
    JsNode *(*parseTemplateElement)(JsParser *p, bool isTagged);
    JsNode *(*parseTemplate)(JsParser *p, bool isTagged);
    JsNode *(*parseObj)(JsParser *p, bool isPattern, JspDestructuringErrors *r);
    JsNode *(*parseProperty)(JsParser *p, bool isPattern, JspDestructuringErrors *r);
    void (*parseGetterSetter)(JsParser *p, JsNode *prop);
    void (*parsePropertyValue)(JsParser *p, JsNode *prop, bool isPattern, bool isGenerator, bool isAsync,
                               int startPos, JsPos startLoc, JspDestructuringErrors *r, bool containsEsc);
    JsNode *(*parsePropertyName)(JsParser *p, JsNode *prop);
    JsNode *(*parseMethod)(JsParser *p, bool isGenerator, bool isAsync, bool allowDirectSuper);
    JsNode *(*parseArrowExpression)(JsParser *p, JsNode *node, JsNodeVec *params, bool isAsync, JspForInit forInit);
    void (*parseFunctionBody)(JsParser *p, JsNode *node, bool isArrowFunction, bool isMethod, JspForInit forInit);
    JsNodeVec (*parseExprList)(JsParser *p, const JsTokenType *close, bool allowTrailingComma, bool allowEmpty,
                               JspDestructuringErrors *r);
    void (*checkUnreserved)(JsParser *p, JsNode *ref);
    JsNode *(*parseIdent)(JsParser *p, bool liberal);
    JsNode *(*parseIdentNode)(JsParser *p);
    JsNode *(*parsePrivateIdent)(JsParser *p);
    JsNode *(*parseYield)(JsParser *p, JspForInit forInit);
    JsNode *(*parseAwait)(JsParser *p, JspForInit forInit);
    // acorn-jsx (JsxParser's virtuals)
    JsNode *(*jsx_parseAttributeValue)(JsParser *p);
    JsNode *(*jsx_parseExpressionContainer)(JsParser *p);
    JsNode *(*jsx_parseOpeningElementAt)(JsParser *p, int startPos, JsPos startLoc);
};

extern const JspVt jsp_vt_base, jsp_vt_jsx, jsp_vt_ts;

/** @brief The Parser constructor (`vt` picks the dialect: &jsp_vt_base,
 *  &jsp_vt_jsx; TypeScript uses tsp_init). */
void jsp_init(JsParser *p, const JspVt *vt, const JsParseOptions *options, const uint16_t *input, int inputLen,
              JsParseResult *out);
/** @brief Frees everything the parser owns (not the result). */
void jsp_destroy(JsParser *p);

JsNode *jsp_parse(JsParser *p);
// parse(), with an error that escapes the recovery recorded (the result is
// then NULL).
JsNode *jsp_parseRecording(JsParser *p);

// ---- helpers ----
int jsp_charAt(const JsParser *p, int i);  // -1 outside the input
bool jsp_lineBreakIn(const JsParser *p, int a, int b);  // lineBreak.test(input.slice(a, b))
int jsp_lineIndentAt(const JsParser *p, int pos);       // columns of leading space/tab on pos's line (recovery)
int jsp_skipWhiteSpaceAt(const JsParser *p, int pos);   // skipWhiteSpace regex from pos, returns end
bool jsp_isKeywordWord(const JsParser *p, StrView w);
bool jsp_inList(const JspNameArray *l, StrView w);
JsPos jsp_curPosition(const JsParser *p);
JsPos jsp_lineInfo(const JsParser *p, int offset);
/** @brief p->value == lit (the token value). */
bool jsp_value_is(const JsParser *p, const char *lit);

// DepthGuard: ++depth (raising "Too deeply nested" past maxDepth), and
// --depth when it is left or thrown through.
typedef struct JspDepthGuard {
    JspUnwind u;
} JspDepthGuard;
void jsp_depth_enter(JsParser *p, JspDepthGuard *g);
void jsp_depth_leave(JsParser *p, JspDepthGuard *g);

// ---- state accessors (acorn's prototypeAccessors) ----
bool jsp_inFunction(JsParser *p);
bool jsp_inGenerator(JsParser *p);
bool jsp_inAsync(JsParser *p);
bool jsp_canAwait(JsParser *p);
bool jsp_allowSuper(JsParser *p);
bool jsp_allowDirectSuper(JsParser *p);
bool jsp_treatFunctionsAsVar(JsParser *p);
bool jsp_allowNewDotTarget(JsParser *p);
bool jsp_inClassStaticBlock(JsParser *p);

// ---- parseutil ----
bool jsp_strictDirective(JsParser *p, int start);
bool jsp_eat(JsParser *p, const JsTokenType *t);
bool jsp_isContextual(const JsParser *p, const char *name);
bool jsp_eatContextual(JsParser *p, const char *name);
void jsp_expectContextual(JsParser *p, const char *name);
bool jsp_canInsertSemicolon(const JsParser *p);
bool jsp_insertSemicolon(JsParser *p);
void jsp_semicolon(JsParser *p);
bool jsp_afterTrailingComma(JsParser *p, const JsTokenType *tokType, bool notNext);
void jsp_expect(JsParser *p, const JsTokenType *t);
bool jsp_isSimpleAssignTarget(JsParser *p, JsNode *expr);

// ---- node ----
JsNode *jsp_newNode(JsParser *p);  // Arena::NewNode: zeroed, loc lines 1
JsNode *jsp_startNode(JsParser *p);
JsNode *jsp_startNodeAt(JsParser *p, int pos, JsPos loc);
JsNode *jsp_finishNode(JsParser *p, JsNode *node, JsNodeType type);
JsNode *jsp_finishNodeAt(JsParser *p, JsNode *node, JsNodeType type, int pos, JsPos loc);
JsNode *jsp_copyNode(JsParser *p, JsNode *node);

// ---- scope ----
void jsp_enterScope(JsParser *p, int flags);
void jsp_exitScope(JsParser *p);
/** @brief Pops scopes (freeing them) down to `depth`. */
void jsp_truncateScopes(JsParser *p, size_t depth);
bool jsp_treatFunctionsAsVarInScope(const JsParser *p, const JspScope *scope);
void jsp_declareName(JsParser *p, StrView name, int bindingType, int pos);
void jsp_checkLocalExport(JsParser *p, JsNode *id);
JspScope *jsp_currentScope(JsParser *p);
JspScope *jsp_currentVarScope(JsParser *p);
JspScope *jsp_currentThisScope(JsParser *p);
void jsp_removeUndefinedExport(JsParser *p, StrView name);

// ---- tokenizer (virtual ones: see JspVt) ----
void jsp_next(JsParser *p, bool ignoreEscapeSequenceInKeyword);
void jsp_nextToken(JsParser *p);
void jsp_readToken(JsParser *p, int code);
void jsp_getTokenFromCode(JsParser *p, int code);
void jsp_updateContext(JsParser *p, const JsTokenType *prevType);
void jsp_updateContextBase(JsParser *p, const JsTokenType *prevType);
const JsTokContext *jsp_curContext(const JsParser *p);  // NULL when empty
bool jsp_braceIsBlock(JsParser *p, const JsTokenType *prevType);
bool jsp_inGeneratorContext(const JsParser *p);
void jsp_overrideContext(JsParser *p, const JsTokContext *tokenCtx);
int jsp_fullCharCodeAtPos(const JsParser *p);
void jsp_skipBlockComment(JsParser *p);
void jsp_skipLineComment(JsParser *p, int startSkip);
void jsp_skipSpace(JsParser *p);
void jsp_finishToken(JsParser *p, const JsTokenType *type);
void jsp_finishToken_val(JsParser *p, const JsTokenType *type, JspU16View val);
void jsp_finishOp(JsParser *p, const JsTokenType *type, int size);
void jsp_readToken_dot(JsParser *p);
void jsp_readToken_slash(JsParser *p);
void jsp_readToken_mult_modulo_exp(JsParser *p, int code);
void jsp_readToken_pipe_amp(JsParser *p, int code);
void jsp_readToken_caret(JsParser *p);
void jsp_readToken_plus_min(JsParser *p, int code);
void jsp_readToken_lt_gt(JsParser *p, int code);
void jsp_readToken_eq_excl(JsParser *p, int code);
void jsp_readToken_question(JsParser *p);
void jsp_readToken_numberSign(JsParser *p);
void jsp_readRegexp(JsParser *p);
bool jsp_readInt(JsParser *p, int radix, int len, bool maybeLegacyOctal, double *out);  // false: acorn's null
void jsp_readRadixNumber(JsParser *p, int radix);
void jsp_readNumber(JsParser *p, bool startsWithDot);
int jsp_readCodePoint(JsParser *p);
void jsp_readString(JsParser *p, int quote);
void jsp_tryReadTemplateToken(JsParser *p);
void jsp_invalidStringToken(JsParser *p, int position, StrView message);
void jsp_readTmplToken(JsParser *p);
void jsp_readInvalidTemplateToken(JsParser *p);
void jsp_readEscapedChar(JsParser *p, bool inTemplate, JspU16Buf *out);
int jsp_readHexChar(JsParser *p, int len);
/** @brief readWord1; the view is valid until the next jsp_readWord1. */
JspU16View jsp_readWord1(JsParser *p);
void jsp_readWord(JsParser *p);

// ---- statements ----
JsNode *jsp_parseTopLevel(JsParser *p, JsNode *node);
bool jsp_isLet(JsParser *p, const char *context);
bool jsp_isAsyncFunction(JsParser *p);
bool jsp_isUsingKeyword(JsParser *p, bool isAwaitUsing, bool isFor);
bool jsp_isAwaitUsing(JsParser *p, bool isFor);
bool jsp_isUsing(JsParser *p, bool isFor);
JsNode *jsp_parseStatement(JsParser *p, const char *context, bool topLevel, JspSvVec *exports);
JsNode *jsp_parseStatementRecovering(JsParser *p, const char *context, bool topLevel, JspSvVec *exports);
JsNode *jsp_parseBreakContinueStatement(JsParser *p, JsNode *node, const char *keyword);
JsNode *jsp_parseDebuggerStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseDoStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseForStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseForAfterInit(JsParser *p, JsNode *node, JsNode *init, int awaitAt);
JsNode *jsp_parseFunctionStatement(JsParser *p, JsNode *node, bool isAsync, bool declarationPosition);
JsNode *jsp_parseIfStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseReturnStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseSwitchStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseThrowStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseCatchClauseParam(JsParser *p);
JsNode *jsp_parseTryStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseVarStatement(JsParser *p, JsNode *node, StrView kind, bool allowMissingInitializer);
JsNode *jsp_parseWhileStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseWithStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseEmptyStatement(JsParser *p, JsNode *node);
JsNode *jsp_parseLabeledStatement(JsParser *p, JsNode *node, StrView maybeName, JsNode *expr, const char *context);
JsNode *jsp_parseExpressionStatement(JsParser *p, JsNode *node, JsNode *expr);
JsNode *jsp_parseBlock(JsParser *p, bool createNewLexicalScope, JsNode *node, bool exitStrict);
JsNode *jsp_parseFor(JsParser *p, JsNode *node, JsNode *init);
JsNode *jsp_parseForIn(JsParser *p, JsNode *node, JsNode *init);
JsNode *jsp_parseVar(JsParser *p, JsNode *node, bool isFor, StrView kind, bool allowMissingInitializer);
void jsp_parseVarId(JsParser *p, JsNode *decl, StrView kind);
JsNode *jsp_parseFunction(JsParser *p, JsNode *node, int statement, bool allowExpressionBody, bool isAsync,
                          JspForInit forInit);
void jsp_parseFunctionParams(JsParser *p, JsNode *node);
JsNode *jsp_parseClass(JsParser *p, JsNode *node, int isStatement);
JsNode *jsp_parseClassElement(JsParser *p, bool constructorAllowsSuper);
bool jsp_isClassElementNameStart(JsParser *p);
void jsp_parseClassElementName(JsParser *p, JsNode *element);
JsNode *jsp_parseClassMethod(JsParser *p, JsNode *method, bool isGenerator, bool isAsync, bool allowsDirectSuper);
JsNode *jsp_parseClassField(JsParser *p, JsNode *field);
JsNode *jsp_parseClassStaticBlock(JsParser *p, JsNode *node);
void jsp_parseClassId(JsParser *p, JsNode *node, int isStatement);
void jsp_parseClassSuper(JsParser *p, JsNode *node);
JspPrivateNameScope *jsp_enterClassBody(JsParser *p);
void jsp_exitClassBody(JsParser *p);
/** @brief Pops privateNameStack entries (freeing them) down to `depth`. */
void jsp_truncatePrivateNames(JsParser *p, size_t depth);
JsNode *jsp_parseExportAllDeclaration(JsParser *p, JsNode *node, JspSvVec *exports);
JsNode *jsp_parseExport(JsParser *p, JsNode *node, JspSvVec *exports);
JsNode *jsp_parseExportDeclaration(JsParser *p, JsNode *node);
JsNode *jsp_parseExportDefaultDeclaration(JsParser *p);
void jsp_checkExport(JsParser *p, JspSvVec *exports, StrView name, int pos);
void jsp_checkExportNode(JsParser *p, JspSvVec *exports, JsNode *name, int pos);
void jsp_checkPatternExport(JsParser *p, JspSvVec *exports, JsNode *pat);
void jsp_checkVariableExport(JsParser *p, JspSvVec *exports, const JsNodeList *decls);
bool jsp_shouldParseExportStatement(JsParser *p);
JsNode *jsp_parseExportSpecifier(JsParser *p, JspSvVec *exports);
JsNodeList jsp_parseExportSpecifiers(JsParser *p, JspSvVec *exports);
JsNode *jsp_parseImport(JsParser *p, JsNode *node);
JsNode *jsp_parseImportSpecifier(JsParser *p);
JsNode *jsp_parseImportDefaultSpecifier(JsParser *p);
JsNode *jsp_parseImportNamespaceSpecifier(JsParser *p);
JsNodeList jsp_parseImportSpecifiers(JsParser *p);
JsNodeList jsp_parseWithClause(JsParser *p);
JsNode *jsp_parseImportAttribute(JsParser *p);
JsNode *jsp_parseModuleExportName(JsParser *p);
void jsp_adaptDirectivePrologue(JsParser *p, const JsNodeList *statements);
bool jsp_isDirectiveCandidate(JsParser *p, JsNode *statement);

// ---- lval ----
JsNode *jsp_toAssignable(JsParser *p, JsNode *node, bool isBinding, JspDestructuringErrors *r);
void jsp_toAssignableList(JsParser *p, JsNode **items, size_t n, bool isBinding);
JsNode *jsp_parseSpread(JsParser *p, JspDestructuringErrors *r);
JsNode *jsp_parseRestBinding(JsParser *p);
JsNode *jsp_parseBindingAtom(JsParser *p);
JsNodeVec jsp_parseBindingList(JsParser *p, const JsTokenType *close, bool allowEmpty, bool allowTrailingComma,
                               bool allowModifiers);
JsNode *jsp_parseAssignableListItem(JsParser *p, bool allowModifiers);
JsNode *jsp_parseBindingListItem(JsParser *p, JsNode *param);  // returns param
JsNode *jsp_parseMaybeDefault(JsParser *p, int startPos, JsPos startLoc, JsNode *left);
void jsp_checkLValSimple(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes);
void jsp_checkLValPattern(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes);
void jsp_checkLValInnerPattern(JsParser *p, JsNode *expr, int bindingType, JspSvVec *checkClashes);

// ---- expressions ----
void jsp_checkPropClash(JsParser *p, JsNode *prop, JspPropHash *propHash, JspDestructuringErrors *r);
JsNode *jsp_parseExpression(JsParser *p, JspForInit forInit, JspDestructuringErrors *r);
JsNode *jsp_parseMaybeAssign(JsParser *p, JspForInit forInit, JspDestructuringErrors *r, bool afterLeftParseParenItem);
JsNode *jsp_parseMaybeConditional(JsParser *p, JspForInit forInit, JspDestructuringErrors *r);
JsNode *jsp_parseExprOps(JsParser *p, JspForInit forInit, JspDestructuringErrors *r);
JsNode *jsp_parseExprOp(JsParser *p, JsNode *left, int leftStartPos, JsPos leftStartLoc, int minPrec,
                        JspForInit forInit);
JsNode *jsp_buildBinary(JsParser *p, int startPos, JsPos startLoc, JsNode *left, JsNode *right, StrView op,
                        bool logical);
JsNode *jsp_parseMaybeUnary(JsParser *p, JspDestructuringErrors *r, bool sawUnary, bool incDec, JspForInit forInit);
JsNode *jsp_parseExprSubscripts(JsParser *p, JspDestructuringErrors *r, JspForInit forInit);
JsNode *jsp_parseSubscripts(JsParser *p, JsNode *base, int startPos, JsPos startLoc, bool noCalls,
                            JspForInit forInit);
bool jsp_shouldParseAsyncArrow(JsParser *p);
JsNode *jsp_parseSubscriptAsyncArrow(JsParser *p, int startPos, JsPos startLoc, JsNodeVec *exprList,
                                     JspForInit forInit);
JsNode *jsp_parseSubscript(JsParser *p, JsNode *base, int startPos, JsPos startLoc, bool noCalls,
                           bool maybeAsyncArrow, bool optionalChained, JspForInit forInit);
JsNode *jsp_parseExprAtom(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew);
JsNode *jsp_parseExprAtomBase(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew);
JsNode *jsp_parseExprAtomDefault(JsParser *p);
JsNode *jsp_parseExprImport(JsParser *p, bool forNew);
JsNode *jsp_parseDynamicImport(JsParser *p, JsNode *node);
JsNode *jsp_parseImportMeta(JsParser *p, JsNode *node);
JsNode *jsp_parseLiteral(JsParser *p);
JsNode *jsp_parseParenExpression(JsParser *p);
bool jsp_shouldParseArrow(JsParser *p, JsNodeVec *exprList);
JsNode *jsp_parseParenAndDistinguishExpression(JsParser *p, bool canBeArrow, JspForInit forInit);
JsNode *jsp_parseParenItem(JsParser *p, JsNode *item);  // returns item
JsNode *jsp_parseParenArrowList(JsParser *p, int startPos, JsPos startLoc, JsNodeVec *exprList, JspForInit forInit);
JsNode *jsp_parseNew(JsParser *p);
JsNode *jsp_parseTemplateElement(JsParser *p, bool isTagged);
JsNode *jsp_parseTemplate(JsParser *p, bool isTagged);
bool jsp_isAsyncProp(JsParser *p, JsNode *prop);
JsNode *jsp_parseObj(JsParser *p, bool isPattern, JspDestructuringErrors *r);
JsNode *jsp_parseProperty(JsParser *p, bool isPattern, JspDestructuringErrors *r);
void jsp_parseGetterSetter(JsParser *p, JsNode *prop);
void jsp_parsePropertyValue(JsParser *p, JsNode *prop, bool isPattern, bool isGenerator, bool isAsync, int startPos,
                            JsPos startLoc, JspDestructuringErrors *r, bool containsEsc);
JsNode *jsp_parsePropertyName(JsParser *p, JsNode *prop);
void jsp_initFunction(JsParser *p, JsNode *node);
JsNode *jsp_parseMethod(JsParser *p, bool isGenerator, bool isAsync, bool allowDirectSuper);
JsNode *jsp_parseArrowExpression(JsParser *p, JsNode *node, JsNodeVec *params, bool isAsync, JspForInit forInit);
void jsp_parseFunctionBody(JsParser *p, JsNode *node, bool isArrowFunction, bool isMethod, JspForInit forInit);
bool jsp_isSimpleParamList(JsParser *p, const JsNodeList *params);
void jsp_checkParams(JsParser *p, JsNode *node, bool allowDuplicates);
JsNodeVec jsp_parseExprList(JsParser *p, const JsTokenType *close, bool allowTrailingComma, bool allowEmpty,
                            JspDestructuringErrors *r);
void jsp_checkUnreserved(JsParser *p, JsNode *ref);
JsNode *jsp_parseIdent(JsParser *p, bool liberal);
JsNode *jsp_parseIdentNode(JsParser *p);
JsNode *jsp_parsePrivateIdent(JsParser *p);
JsNode *jsp_parseYield(JsParser *p, JspForInit forInit);
JsNode *jsp_parseAwait(JsParser *p, JspForInit forInit);

// ---- errors (virtual ones: see JspVt) ----
void jsp_raiseRecoverable(JsParser *p, int at, StrView message);
void jsp_checkPatternErrors(JsParser *p, JspDestructuringErrors *r, bool isAssign);
bool jsp_checkExpressionErrors(JsParser *p, JspDestructuringErrors *r, bool andThrow);
void jsp_checkYieldAwaitInDefaultParams(JsParser *p);

// ---- regexp (js_parse_regexp.c) ----
// validateRegExpFlags + validateRegExpPattern
void jsp_validateRegExpFlagsAndPattern(JsParser *p, int start, JspU16View pattern, JspU16View flags);

// ---- recovery ----
void jsp_takeSnapshot(JsParser *p, JspSnapshot *s);
void jsp_restoreSnapshot(JsParser *p, const JspSnapshot *s);
/** @brief Pops `s`'s copies off the snapshot stacks (the C++ Snapshot's destructor). */
void jsp_releaseSnapshot(JsParser *p, const JspSnapshot *s);
// After an error in a statement (or class member) that began at the
// snapshot: skip to where parsing can resume.
void jsp_resync(JsParser *p, const JspSnapshot *s, int errorPos, bool inClassBody, bool topLevel);

// ---------------------------------------------------------------- JSX (js_parse_jsx.c)

void jsxp_jsx_readToken(JsParser *p);
/** @brief Appends jsx_readNewLine's text to `out`. */
void jsxp_jsx_readNewLine(JsParser *p, bool normalizeCRLF, JspU16Buf *out);
void jsxp_jsx_readString(JsParser *p, int quote);
/** @brief Appends jsx_readEntity's text to `out`. */
void jsxp_jsx_readEntity(JsParser *p, JspU16Buf *out);
void jsxp_jsx_readWord(JsParser *p);
JsNode *jsxp_jsx_parseIdentifier(JsParser *p);
JsNode *jsxp_jsx_parseNamespacedName(JsParser *p);
JsNode *jsxp_jsx_parseElementName(JsParser *p);  // NULL: acorn's ''
JsNode *jsxp_jsx_parseAttributeValue(JsParser *p);
JsNode *jsxp_jsx_parseEmptyExpression(JsParser *p);
JsNode *jsxp_jsx_parseExpressionContainer(JsParser *p);
JsNode *jsxp_jsx_parseAttribute(JsParser *p);
JsNode *jsxp_jsx_parseOpeningElementAt(JsParser *p, int startPos, JsPos startLoc);
JsNode *jsxp_jsx_parseClosingElementAt(JsParser *p, int startPos, JsPos startLoc);
JsNode *jsxp_jsx_parseElementAt(JsParser *p, int startPos, JsPos startLoc);
JsNode *jsxp_jsx_parseText(JsParser *p);
JsNode *jsxp_jsx_parseElement(JsParser *p);
JsNode *jsxp_parseExprAtom(JsParser *p, JspDestructuringErrors *r, JspForInit forInit, bool forNew);
void jsxp_readToken(JsParser *p, int code);
void jsxp_updateContext(JsParser *p, const JsTokenType *prevType);

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}
#endif

#endif  // MEP_JS_PARSE_PARSER_H
