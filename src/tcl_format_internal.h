#ifndef MEP_TCL_FORMAT_INTERNAL_H
#define MEP_TCL_FORMAT_INTERNAL_H

// Internals of mep's Tcl formatter (tcl_format.c): the syntax tree,
// lexer and parser ported from tclint 0.6.2's syntax_tree.py, lexer.py,
// parser.py and commands/builtin.py (MIT, Noah Moroze). The parser knows
// which arguments of Tcl's builtin commands are scripts, expressions or
// lists -- that is what the formatter recurses into.

#include <stdbool.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "tcl_format.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TclFormatNode TclFormatNode;

typedef struct TclFormatPos {
#ifdef __cplusplus
    int line = 1, col = 1;
#else
    int line, col;
#endif
} TclFormatPos;

typedef enum TclFormatTokenKind {
    TCL_FMT_TOKEN_EOF,
    TCL_FMT_TOKEN_BS_NL,
    TCL_FMT_TOKEN_BS_SUB,
    TCL_FMT_TOKEN_NEWLINE,
    TCL_FMT_TOKEN_SEMI,
    TCL_FMT_TOKEN_WS,
    TCL_FMT_TOKEN_QUOTE,
    TCL_FMT_TOKEN_ARG_EXP,
    TCL_FMT_TOKEN_L_BRACE,
    TCL_FMT_TOKEN_R_BRACE,
    TCL_FMT_TOKEN_STAR,
    TCL_FMT_TOKEN_L_BRACKET,
    TCL_FMT_TOKEN_R_BRACKET,
    TCL_FMT_TOKEN_DOLLAR,
    TCL_FMT_TOKEN_L_PAREN,
    TCL_FMT_TOKEN_R_PAREN,
    TCL_FMT_TOKEN_HASH,
    TCL_FMT_TOKEN_ALPHA,
    TCL_FMT_TOKEN_NUM,
    TCL_FMT_TOKEN_NS_SEP,
    TCL_FMT_TOKEN_CHAR,
    TCL_FMT_TOKEN_CONTENTS,
} TclFormatTokenKind;

typedef struct TclFormatLexer {
    StrView text, value;
    size_t offset, braced_depth;
    TclFormatPos cursor, position;
    TclFormatTokenKind kind;
} TclFormatLexer;

void tcl_format_lexer_init(TclFormatLexer *lexer, StrView text, TclFormatPos start);
void tcl_format_lexer_next(TclFormatLexer *lexer);
void tcl_format_lexer_push(TclFormatLexer *lexer);
void tcl_format_lexer_pop(TclFormatLexer *lexer);

bool tcl_format_integer(StrView text, bool full);
bool tcl_format_float(StrView text, bool full);
bool tcl_format_boolean(StrView text);
bool tcl_format_math_function(StrView text);
bool tcl_format_python_int(StrView text);
bool tcl_format_python_float(StrView text);

typedef enum TclFormatOperand {
    TCL_FMT_OPERAND_INVALID, TCL_FMT_OPERAND_LITERAL, TCL_FMT_OPERAND_FUNCTION,
} TclFormatOperand;

TclFormatOperand tcl_format_bare_operand(TclFormatLexer *lexer, Str *value);
bool tcl_format_operator(TclFormatLexer *lexer, Str *value);
bool tcl_format_unary_operator(const TclFormatLexer *lexer);
void tcl_format_skip_expr_space(TclFormatLexer *lexer);

typedef enum TclFormatKind {
    TCL_FORMAT_SCRIPT,
    TCL_FORMAT_COMMENT,
    TCL_FORMAT_COMMAND,
    TCL_FORMAT_COMMAND_SUB,
    TCL_FORMAT_BARE_WORD,
    TCL_FORMAT_BRACED_WORD,
    TCL_FORMAT_QUOTED_WORD,
    TCL_FORMAT_COMPOUND,
    TCL_FORMAT_VAR_SUB,
    TCL_FORMAT_ARG_EXPANSION,
    TCL_FORMAT_LIST,
    TCL_FORMAT_EXPRESSION,
    TCL_FORMAT_BRACED_EXPRESSION,
    TCL_FORMAT_PAREN_EXPRESSION,
    TCL_FORMAT_UNARY_OP,
    TCL_FORMAT_BINARY_OP,
    TCL_FORMAT_TERNARY_OP,
    TCL_FORMAT_FUNCTION,
    TCL_FORMAT_LITERAL_BLOCK,
} TclFormatKind;

typedef struct TclFormatChildren {
    TclFormatNode **items;
    size_t len, cap;
#ifdef __cplusplus
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    TclFormatNode **begin() { return items; }
    TclFormatNode **end() { return len ? items + len : items; }
    TclFormatNode *const *begin() const { return items; }
    TclFormatNode *const *end() const { return len ? items + len : items; }
    TclFormatNode *&operator[](size_t i) { return items[i]; }
    TclFormatNode *operator[](size_t i) const { return items[i]; }
#endif
} TclFormatChildren;

struct TclFormatNode {
    TclFormatKind kind;
    TclFormatPos pos, end;
    bool braced, paren;
    Str value;
    TclFormatChildren kids;
    StrList block;
};

void tcl_format_children_append(TclFormatChildren *children, TclFormatNode *const *nodes, size_t count);
void tcl_format_children_set(TclFormatChildren *children, TclFormatNode *const *nodes, size_t count);

typedef struct TclFormatArena {
    Arena storage;
    ARRAY(TclFormatNode *) nodes;
} TclFormatArena;

typedef struct TclFormatParserState {
    TclFormatArena arena;
    int depth, expr_depth;
} TclFormatParserState;

typedef enum TclFormatExprStatus {
    TCL_FMT_EXPR_OK, TCL_FMT_EXPR_ARGUMENT, TCL_FMT_EXPR_DEPTH, TCL_FMT_EXPR_SYNTAX, TCL_FMT_EXPR_CALLBACK,
} TclFormatExprStatus;

typedef struct TclFormatExprError {
    TclFormatExprStatus status;
    TclFormatPos position;
    Str message;
} TclFormatExprError;

typedef bool (*TclFormatExprWordFn)(void *context, TclFormatTokenKind kind, TclFormatNode **node);
TclFormatNode *tcl_format_expression(TclFormatParserState *state, TclFormatLexer *lexer, int depth_limit,
                                     TclFormatExprWordFn word, void *context, TclFormatExprError *error);

typedef enum TclFormatParseStatus {
    TCL_FORMAT_PARSE_OK, TCL_FORMAT_PARSE_SYNTAX, TCL_FORMAT_PARSE_DEPTH, TCL_FORMAT_PARSE_STOP,
} TclFormatParseStatus;

typedef struct TclFormatWordError {
    TclFormatExprStatus status;
    TclFormatPos position;
    const char *message;
} TclFormatWordError;

void tcl_format_contents_position(const TclFormatNode *node, TclFormatPos *position);
TclFormatNode *tcl_format_braced_word(TclFormatParserState *state, TclFormatLexer *lexer,
                                      TclFormatWordError *error);
TclFormatNode *tcl_format_list(TclFormatParserState *state, TclFormatNode *word, int depth_limit,
                               TclFormatWordError *error);

typedef enum TclFormatWordMode {
    TCL_FMT_WORD_BARE, TCL_FMT_WORD_QUOTED, TCL_FMT_WORD_VARIABLE,
} TclFormatWordMode;

bool tcl_format_word_delimiter(TclFormatTokenKind kind, bool command_sub);
TclFormatNode *tcl_format_word(TclFormatParserState *state, TclFormatLexer *lexer, TclFormatWordMode mode,
                               bool in_sub, TclFormatExprWordFn command, void *context, TclFormatWordError *error);

typedef enum TclFormatBuiltin {
    TCL_FMT_BUILTIN_NONE,
    TCL_FMT_BUILTIN_INVALID,
    TCL_FMT_BUILTIN_COUNT,
    TCL_FMT_BUILTIN_AFTER,
    TCL_FMT_BUILTIN_EVAL,
    TCL_FMT_BUILTIN_APPLY,
    TCL_FMT_BUILTIN_CATCH,
    TCL_FMT_BUILTIN_DICT_FILTER,
    TCL_FMT_BUILTIN_DICT_FOR,
    TCL_FMT_BUILTIN_DICT_UPDATE,
    TCL_FMT_BUILTIN_DICT_WITH,
    TCL_FMT_BUILTIN_EXPR,
    TCL_FMT_BUILTIN_FOR,
    TCL_FMT_BUILTIN_FOREACH,
    TCL_FMT_BUILTIN_IF,
    TCL_FMT_BUILTIN_NESTED_EVAL,
    TCL_FMT_BUILTIN_LMAP,
    TCL_FMT_BUILTIN_NS_CODE,
    TCL_FMT_BUILTIN_NS_UNKNOWN,
    TCL_FMT_BUILTIN_PROC,
    TCL_FMT_BUILTIN_SWITCH,
    TCL_FMT_BUILTIN_TIME,
    TCL_FMT_BUILTIN_TIMERATE,
    TCL_FMT_BUILTIN_TRY,
    TCL_FMT_BUILTIN_WHILE,
} TclFormatBuiltin;

TclFormatBuiltin tcl_format_builtin(StrView name, TclFormatNode *const *args, size_t count, size_t *prefix);
bool tcl_format_builtin_arity(TclFormatBuiltin kind, size_t count);

typedef enum TclFormatArgumentKind {
    TCL_FMT_ARGUMENT_KEEP, TCL_FMT_ARGUMENT_SCRIPT, TCL_FMT_ARGUMENT_EXPRESSION, TCL_FMT_ARGUMENT_LIST,
} TclFormatArgumentKind;

typedef TclFormatNode *(*TclFormatRewriteArgFn)(void *context, TclFormatNode *node, TclFormatArgumentKind kind);
bool tcl_format_rewrite_control(TclFormatParserState *state, TclFormatBuiltin kind, TclFormatNode *const *args, size_t count,
                                 TclFormatRewriteArgFn rewrite, void *context, TclFormatChildren *out);


bool tcl_format_builtin_positional(TclFormatBuiltin kind);
TclFormatArgumentKind tcl_format_builtin_argument(TclFormatBuiltin kind, size_t index, size_t count);
bool tcl_format_builtin_time_argument(const TclFormatNode *argument);

typedef struct TclFormatArgCount {
    size_t count;
    bool expansion;
} TclFormatArgCount;

void tcl_format_argument_count(TclFormatParserState *state, TclFormatNode *const *args, size_t count,
                               int depth_limit, TclFormatArgCount *result, TclFormatWordError *error);
bool tcl_format_eval_text(TclFormatNode *const *args, size_t count, Str *script);

bool tcl_format_rewrite_builtin(TclFormatParserState *state, StrView name, TclFormatChildren *args,
                                  int limit, TclFormatRewriteArgFn rewrite, void *context,
                                  TclFormatWordError *error);

TclFormatParseStatus tcl_format_parse_source(TclFormatParserState *state, StrView text,
                                             TclFormatNode **tree, Str *message, int *line);
void tcl_format_print(const TclFormatOptions *options, StrView source, const TclFormatNode *tree, Str *out);

void tcl_format_arena_init(TclFormatArena *arena);
TclFormatNode *tcl_format_node_new(TclFormatArena *arena, TclFormatKind kind);
void tcl_format_arena_free(TclFormatArena *arena);
const Str *tcl_format_node_contents(const TclFormatNode *node);
bool tcl_format_same_tree(const TclFormatNode *left, const TclFormatNode *right);
bool tcl_format_depth_enter(int *depth, int limit);
void tcl_format_depth_leave(int *depth);

#ifdef __cplusplus
}

#endif  // __cplusplus
#endif  // MEP_TCL_FORMAT_INTERNAL_H
