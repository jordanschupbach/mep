#ifndef MEP_LUA_FORMAT_CST_H
#define MEP_LUA_FORMAT_CST_H

// The concrete syntax tree behind mep's Lua formatter (lua_format.h): every
// token keeps its leading and trailing trivia (whitespace and comments), the
// way full-moon -- the parser StyLua formats with -- attaches them: a token's
// trailing trivia runs to the end of its line (through the newline), and
// everything else before the next token is that token's leading trivia.
// The node shapes follow full-moon's AST too (Var / FunctionCall with
// prefix + suffixes, Punctuated lists, ContainedSpan brackets) because
// StyLua's layout rules are written against them.
//
// Every node, token array and token text lives in one Arena (one per
// format call) and is immutable once built: the formatter shares subtrees
// freely and "changes" a node by copying it shallowly and copying the path
// down to the token it edits (lf_first_tok_mut / lf_last_tok_mut), which is
// what the C++ original's deep copies amounted to.

#include <stdbool.h>
#include <stddef.h>

#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LfTT {
    LF_TT_WHITESPACE,
    LF_TT_SINGLE_LINE_COMMENT,
    LF_TT_MULTI_LINE_COMMENT,
    LF_TT_SHEBANG,
    LF_TT_NUMBER,
    LF_TT_STRING,
    LF_TT_IDENTIFIER,
    LF_TT_SYMBOL,
    LF_TT_EOF
} LfTT;

typedef struct LfToken {
    LfTT type;
    int blocks;    // `=` count of a long comment / long string
    char quote;    // '"', '\'', or '[' for a long string
    StrView text;  // whitespace chars, comment body, number text, string body, name, symbol
    size_t start;  // byte offsets in the source (0 for tokens the formatter made)
    size_t end;
} LfToken;

/** @brief A token array; never written to once another node can see it. */
typedef struct LfTokens {
    LfToken *items;
    size_t len;
} LfTokens;

bool lf_token_is_trivia(const LfToken *t);
bool lf_token_is_comment(const LfToken *t);
bool lf_token_is_symbol(const LfToken *t, const char *s);
void lf_append_token_text(Str *out, const LfToken *t);
/** @brief The length lf_append_token_text would append. */
size_t lf_token_text_len(const LfToken *t);

typedef struct LfTokenRef {
    LfTokens leading;
    LfToken tok;
    LfTokens trailing;
} LfTokenRef;

/** @brief One Punctuated element: a node pointer (its kind fixed by the list) and its separator. */
typedef struct LfPair {
    const void *value;
    bool has_punct;
    LfTokenRef punct;
} LfPair;

typedef struct LfList {
    LfPair *pairs;
    size_t len;
    size_t cap;  // for the function building it; a list others can see is never pushed to
} LfList;

typedef struct LfSpan {
    LfTokenRef open;
    LfTokenRef close;
} LfSpan;

typedef struct LfExpr LfExpr;
typedef struct LfBlock LfBlock;
typedef struct LfFunctionCall LfFunctionCall;
typedef struct LfTable LfTable;
typedef struct LfFunctionBody LfFunctionBody;
typedef struct LfStmt LfStmt;

typedef enum LfEK {
    LF_EK_BINARY,
    LF_EK_PAREN,
    LF_EK_UNARY,
    LF_EK_FUNCTION,
    LF_EK_CALL,
    LF_EK_TABLE,
    LF_EK_NUMBER,
    LF_EK_STRING,
    LF_EK_SYMBOL,
    LF_EK_VAR
} LfEK;

typedef struct LfAnonFn {
    LfTokenRef function_token;
    const LfFunctionBody *body;
} LfAnonFn;

typedef struct LfPrefix {
    bool is_name;
    LfTokenRef name;
    const LfExpr *expr;  // a Parentheses expression
} LfPrefix;

typedef enum LfArgsKind { LF_ARGS_PARENS, LF_ARGS_STRING, LF_ARGS_TABLE } LfArgsKind;

typedef struct LfFunctionArgs {
    LfArgsKind kind;
    LfSpan parens;
    LfList args;  // of LfExpr
    LfTokenRef str;
    const LfTable *table;
} LfFunctionArgs;

typedef struct LfIndex {
    bool is_dot;
    LfTokenRef dot, name;  // Dot
    LfSpan brackets;       // Brackets
    const LfExpr *expr;
} LfIndex;

typedef enum LfSuffixKind { LF_SUFFIX_ANON, LF_SUFFIX_METHOD, LF_SUFFIX_INDEX } LfSuffixKind;

typedef struct LfSuffix {
    LfSuffixKind kind;
    LfFunctionArgs args;              // ANON, METHOD
    LfTokenRef colon, method_name;    // METHOD
    LfIndex index;                    // INDEX
} LfSuffix;

bool lf_suffix_is_call(const LfSuffix *s);

// A FunctionCall or VarExpression: prefix then suffixes.
struct LfFunctionCall {
    LfPrefix prefix;
    LfSuffix *suffixes;
    size_t nsuffixes;
};

typedef struct LfVar {
    bool is_name;
    LfTokenRef name;
    const LfFunctionCall *expr;  // VarExpression
} LfVar;

struct LfExpr {
    LfEK kind;
    LfTokenRef tok;           // Number/String/Symbol token, the operator of Binary/Unary
    const LfExpr *lhs, *rhs;  // Binary lhs/rhs; Unary and Paren keep their operand in rhs
    LfSpan contained;         // Paren
    const LfAnonFn *func;
    const LfFunctionCall *call;
    const LfTable *table;
    const LfVar *var;
};

typedef enum LfFieldKind { LF_FIELD_EXPR_KEY, LF_FIELD_NAME_KEY, LF_FIELD_NO_KEY } LfFieldKind;

typedef struct LfField {
    LfFieldKind kind;
    LfSpan brackets;      // EXPR_KEY
    const LfExpr *key;    // EXPR_KEY
    LfTokenRef name;      // NAME_KEY
    LfTokenRef equal;
    const LfExpr *value;  // value (NO_KEY: the expression)
} LfField;

struct LfTable {
    LfSpan braces;
    LfList fields;  // of LfField
};

typedef struct LfLastStmt {
    bool is_break;
    LfTokenRef token;  // `break` / `return`
    LfList returns;    // of LfExpr
} LfLastStmt;

typedef struct LfStmtSemi {
    const LfStmt *stmt;
    bool has_semi;
    LfTokenRef semi;
} LfStmtSemi;

typedef struct LfLastPair {
    LfLastStmt stmt;
    bool has_semi;
    LfTokenRef semi;
} LfLastPair;

struct LfBlock {
    LfStmtSemi *stmts;
    size_t nstmts;
    size_t cap;
    const LfLastPair *last;  // NULL when the block has no last statement
};

struct LfFunctionBody {
    LfSpan parens;
    LfList params;  // of LfTokenRef
    LfBlock block;
    LfTokenRef end_token;
};

typedef struct LfAttribute {
    LfSpan brackets;
    LfTokenRef name;
} LfAttribute;

typedef struct LfElseIf {
    LfTokenRef elseif_token;
    const LfExpr *cond;
    LfTokenRef then_token;
    LfBlock block;
} LfElseIf;

typedef struct LfFunctionName {
    LfList names;  // of LfTokenRef
    bool has_method;
    LfTokenRef method_colon, method_name;
} LfFunctionName;

typedef enum LfSK {
    LF_SK_ASSIGNMENT,
    LF_SK_DO,
    LF_SK_CALL,
    LF_SK_FUNCTION_DECL,
    LF_SK_GENERIC_FOR,
    LF_SK_IF,
    LF_SK_LOCAL,
    LF_SK_LOCAL_FUNCTION,
    LF_SK_NUMERIC_FOR,
    LF_SK_REPEAT,
    LF_SK_WHILE,
    LF_SK_GOTO,
    LF_SK_LABEL
} LfSK;

struct LfStmt {
    LfSK kind;
    // Assignment
    LfList vars;  // of LfVar
    // Assignment, Local, NumericFor `=`
    bool has_equal;
    LfTokenRef equal;
    // Assignment, Local, GenericFor expressions
    LfList exprs;  // of LfExpr
    // Local / LocalFunction `local`
    LfTokenRef local_token;
    // Local names, GenericFor names
    LfList names;  // of LfTokenRef
    const LfAttribute **attributes;  // NULL entries: no attribute
    size_t nattributes;
    size_t attributes_cap;
    // Call
    const LfFunctionCall *call;
    // Do, While, NumericFor, GenericFor, If, Repeat bodies
    const LfBlock *block;
    // first keyword: do / for / if / repeat / while / function / goto / `::`
    LfTokenRef first;
    LfTokenRef end_token;  // end / `::` (Label right colons) / until (Repeat)
    // While / If / Repeat condition, NumericFor start
    const LfExpr *cond;
    LfTokenRef do_token;  // do / then / in (GenericFor in) ; NumericFor `do`
    LfTokenRef in_token;
    // NumericFor
    LfTokenRef index_var;
    LfTokenRef comma1;
    const LfExpr *limit;
    bool has_comma2;
    LfTokenRef comma2;
    const LfExpr *step;
    // If
    LfElseIf *elseifs;
    size_t nelseifs;
    size_t elseifs_cap;
    bool has_else;
    LfTokenRef else_token;
    const LfBlock *else_block;
    // FunctionDecl / LocalFunction
    LfFunctionName fname;
    LfTokenRef name;            // LocalFunction name, Goto/Label name
    LfTokenRef function_token;  // LocalFunction `function`
    const LfFunctionBody *body;
};

typedef struct LfAst {
    LfBlock block;
    LfTokenRef eof;
} LfAst;

typedef struct LfParseError {
    StrView message;  // in the arena
    int line;
} LfParseError;

/** @brief Lexes and parses Lua (5.1-5.4 plus the shared extensions StyLua accepts); the tree lives in `arena`. */
bool lf_parse(Arena *arena, StrView src, LfAst *out, LfParseError *err);

/** @brief Lexes `src` into tokens (trivia included); false on a lexing error. */
bool lf_lex(Arena *arena, StrView src, LfTokens *out, LfParseError *err);

// ---- node kinds: what the generic walks, prints and token lookups take -------

typedef enum LfNodeKind {
    LF_N_TOKREF,
    LF_N_EXPR,
    LF_N_VAR,
    LF_N_PREFIX,
    LF_N_SUFFIX,
    LF_N_ARGS,
    LF_N_INDEX,
    LF_N_CALL,
    LF_N_FIELD,
    LF_N_TABLE,
    LF_N_BODY,
    LF_N_ATTR,
    LF_N_FNAME,
    LF_N_STMT,
    LF_N_LAST,
    LF_N_BLOCK,
    LF_N_SPAN,
    LF_N_LIST_EXPR,  // LfList of LfExpr
    LF_N_LIST_VAR,
    LF_N_LIST_TOKREF,
    LF_N_LIST_FIELD
} LfNodeKind;

/** @brief The element kind of a list kind. */
LfNodeKind lf_list_elem_kind(LfNodeKind list_kind);

// ---- printing -------------------------------------------------------------

/** @brief Appends the node's text (Print in the C++ original). */
void lf_print(Str *out, LfNodeKind kind, const void *node);
/** @brief Appends the whole tree's text. */
void lf_print_ast(Str *out, const LfAst *ast);

#ifdef __cplusplus
}
#endif

#endif  // MEP_LUA_FORMAT_CST_H
