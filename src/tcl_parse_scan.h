#ifndef MEP_TCL_PARSE_SCAN_H
#define MEP_TCL_PARSE_SCAN_H

#include "base/str.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

enum TclParseCharType {
    TCL_PARSE_TYPE_NORMAL = 0,
    TCL_PARSE_TYPE_SPACE = 0x1,
    TCL_PARSE_TYPE_COMMAND_END = 0x2,
    TCL_PARSE_TYPE_SUBS = 0x4,
    TCL_PARSE_TYPE_QUOTE = 0x8,
    TCL_PARSE_TYPE_CLOSE_PAREN = 0x10,
    TCL_PARSE_TYPE_CLOSE_BRACK = 0x20,
    TCL_PARSE_TYPE_BRACE = 0x40,
};

enum TclParseLexeme {
    TCL_PARSE_NODE_TYPE = 0xC0,
    TCL_PARSE_BINARY = 0x40,
    TCL_PARSE_UNARY = 0x80,
    TCL_PARSE_LEAF = 0xC0,
    TCL_PARSE_PLUS = 1,
    TCL_PARSE_MINUS = 2,
    TCL_PARSE_BAREWORD = 3,
    TCL_PARSE_INCOMPLETE = 4,
    TCL_PARSE_INVALID = 5,
    TCL_PARSE_NUMBER = TCL_PARSE_LEAF | 1,
    TCL_PARSE_SCRIPT = TCL_PARSE_LEAF | 2,
    TCL_PARSE_BOOLEAN = TCL_PARSE_LEAF | TCL_PARSE_BAREWORD,
    TCL_PARSE_BRACED = TCL_PARSE_LEAF | 4,
    TCL_PARSE_VARIABLE = TCL_PARSE_LEAF | 5,
    TCL_PARSE_QUOTED = TCL_PARSE_LEAF | 6,
    TCL_PARSE_EMPTY = TCL_PARSE_LEAF | 7,
    TCL_PARSE_UNARY_PLUS = TCL_PARSE_UNARY | TCL_PARSE_PLUS,
    TCL_PARSE_UNARY_MINUS = TCL_PARSE_UNARY | TCL_PARSE_MINUS,
    TCL_PARSE_FUNCTION = TCL_PARSE_UNARY | TCL_PARSE_BAREWORD,
    TCL_PARSE_START = TCL_PARSE_UNARY | 4,
    TCL_PARSE_OPEN_PAREN = TCL_PARSE_UNARY | 5,
    TCL_PARSE_NOT = TCL_PARSE_UNARY | 6,
    TCL_PARSE_BIT_NOT = TCL_PARSE_UNARY | 7,
    TCL_PARSE_BINARY_PLUS = TCL_PARSE_BINARY | TCL_PARSE_PLUS,
    TCL_PARSE_BINARY_MINUS = TCL_PARSE_BINARY | TCL_PARSE_MINUS,
    TCL_PARSE_COMMA = TCL_PARSE_BINARY | 3,
    TCL_PARSE_MULT = TCL_PARSE_BINARY | 4,
    TCL_PARSE_DIVIDE = TCL_PARSE_BINARY | 5,
    TCL_PARSE_MOD = TCL_PARSE_BINARY | 6,
    TCL_PARSE_LESS = TCL_PARSE_BINARY | 7,
    TCL_PARSE_GREATER = TCL_PARSE_BINARY | 8,
    TCL_PARSE_BIT_AND = TCL_PARSE_BINARY | 9,
    TCL_PARSE_BIT_XOR = TCL_PARSE_BINARY | 10,
    TCL_PARSE_BIT_OR = TCL_PARSE_BINARY | 11,
    TCL_PARSE_QUESTION = TCL_PARSE_BINARY | 12,
    TCL_PARSE_COLON = TCL_PARSE_BINARY | 13,
    TCL_PARSE_LEFT_SHIFT = TCL_PARSE_BINARY | 14,
    TCL_PARSE_RIGHT_SHIFT = TCL_PARSE_BINARY | 15,
    TCL_PARSE_LEQ = TCL_PARSE_BINARY | 16,
    TCL_PARSE_GEQ = TCL_PARSE_BINARY | 17,
    TCL_PARSE_EQUAL = TCL_PARSE_BINARY | 18,
    TCL_PARSE_NEQ = TCL_PARSE_BINARY | 19,
    TCL_PARSE_AND = TCL_PARSE_BINARY | 20,
    TCL_PARSE_OR = TCL_PARSE_BINARY | 21,
    TCL_PARSE_STREQ = TCL_PARSE_BINARY | 22,
    TCL_PARSE_STRNEQ = TCL_PARSE_BINARY | 23,
    TCL_PARSE_EXPON = TCL_PARSE_BINARY | 24,
    TCL_PARSE_IN_LIST = TCL_PARSE_BINARY | 25,
    TCL_PARSE_NOT_IN_LIST = TCL_PARSE_BINARY | 26,
    TCL_PARSE_CLOSE_PAREN = TCL_PARSE_BINARY | 27,
    TCL_PARSE_END = TCL_PARSE_BINARY | 28,
};

enum TclParsePrecedence {
    TCL_PARSE_PREC_END = 1, TCL_PARSE_PREC_START, TCL_PARSE_PREC_CLOSE_PAREN, TCL_PARSE_PREC_OPEN_PAREN, TCL_PARSE_PREC_COMMA, TCL_PARSE_PREC_CONDITIONAL, TCL_PARSE_PREC_OR,
    TCL_PARSE_PREC_AND, TCL_PARSE_PREC_BIT_OR, TCL_PARSE_PREC_BIT_XOR, TCL_PARSE_PREC_BIT_AND, TCL_PARSE_PREC_EQUAL, TCL_PARSE_PREC_COMPARE, TCL_PARSE_PREC_SHIFT, TCL_PARSE_PREC_ADD,
    TCL_PARSE_PREC_MULT, TCL_PARSE_PREC_EXPON, TCL_PARSE_PREC_UNARY,
};

unsigned tcl_parse_char_type(char c);
bool tcl_parse_is_bareword(char c);
unsigned char tcl_parse_precedence(unsigned char lexeme);
int tcl_parse_lexeme(StrView text, int text_end, int start, int count, unsigned char *lexeme, bool *is_double);

#ifdef __cplusplus
enum class TclParseTokenType {
    Word,        // a word with substitutions; num_components tokens follow
    SimpleWord,  // a word that is one Text token (which follows)
    ExpandWord,  // {*}word
    Text,
    Bs,          // a backslash sequence
    Command,     // [script], brackets included
    Variable,    // $name, ${name}, $name(index): a Text token (the name) then the index tokens
    SubExpr,     // expression tokens, unused by the script parser
    Operator,
};

struct TclParseToken {
    TclParseTokenType type = TclParseTokenType::Text;
    int start = 0;
    int size = 0;
    int num_components = 0;
};
#else
typedef enum TclParseTokenType {
    TCL_TOKEN_WORD,
    TCL_TOKEN_SIMPLEWORD,
    TCL_TOKEN_EXPANDWORD,
    TCL_TOKEN_TEXT,
    TCL_TOKEN_BS,
    TCL_TOKEN_COMMAND,
    TCL_TOKEN_VARIABLE,
    TCL_TOKEN_SUBEXPR,
    TCL_TOKEN_OPERATOR,
} TclParseTokenType;

typedef struct TclParseToken {
    TclParseTokenType type;
    int start, size, num_components;
} TclParseToken;
#endif

typedef ARRAY(TclParseToken) TclParseTokens;

typedef struct TclParseCommand {
    int comment_start, comment_size;
    int command_start, command_size;
    int num_words, term;
    TclParseTokens tokens;
} TclParseCommand;

typedef struct TclParseState {
    StrView text;
    int end;
    TclParseTokens *tokens;
    const char **message;
    int term, depth;
    bool incomplete;
} TclParseState;

bool tcl_parse_command(TclParseState *p, int start, int count, bool nested, TclParseCommand *command);
int tcl_parse_all_whitespace(StrView text, int end, int start, int count);
bool tcl_parse_var_name(TclParseState *p, int start, int count);
bool tcl_parse_braces(TclParseState *p, int start, int count, int *term);
bool tcl_parse_quoted_string(TclParseState *p, int start, int count, int *term);

typedef ARRAY(TclParseCommand) TclParseCommands;

typedef struct TclParseScript {
    TclParseCommands commands;
    const char *message;
    int end, error_pos;
    bool incomplete;
} TclParseScript;

void tcl_parse_script(StrView text, int start, int end, bool nested, TclParseScript *out);
void tcl_parse_script_free(TclParseScript *script);
bool tcl_parse_word_literal(StrView text, const TclParseToken *tokens, size_t count, size_t word, Str *out);

typedef struct TclParseName {
    int start, size;
} TclParseName;

typedef ARRAY(TclParseName) TclParseNames;

typedef struct TclParseExpr {
    TclParseTokens tokens;
    TclParseNames functions, literals;
    Str message;
    int error_pos;
    bool failed, incomplete;
} TclParseExpr;

void tcl_parse_expr(StrView text, int start, int end, TclParseExpr *out);
void tcl_parse_expr_free(TclParseExpr *expr);

int tcl_parse_utf8_len(unsigned char lead);
int tcl_parse_backslash(StrView text, int end, int start, int count, Str *output);

int tcl_parse_number(StrView text, int start, int end, bool *is_double);
bool tcl_parse_boolean(StrView text);

typedef struct TclParseListElement {
#ifdef __cplusplus
    int start = 0, size = 0;
    bool braced = false, quoted = false, literal = true;
#else
    int start, size;
    bool braced, quoted, literal;
#endif
} TclParseListElement;

typedef ARRAY(TclParseListElement) TclParseListElements;

bool tcl_parse_split_list(StrView text, int start, int end, TclParseListElements *out, Str *error, int *error_pos);
void tcl_parse_element_value(StrView text, const TclParseListElement *element, Str *output);

#ifdef __cplusplus
}
#endif

#endif
