#ifndef MEP_OCTAVE_LEX_PATTERNS_H
#define MEP_OCTAVE_LEX_PATTERNS_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
enum class OctaveTokenKind : uint8_t {
#define OCTAVE_TOKEN(name) name
#else
typedef uint8_t OctaveTokenKind;
enum {
#define OCTAVE_TOKEN(name) OCTAVE_TOKEN_##name
#endif
    OCTAVE_TOKEN(Eof),
    OCTAVE_TOKEN(Newline),     // a statement-ending newline ('\n' token)
    OCTAVE_TOKEN(Comma),       // ',' (possibly synthetic: a separator the lexer inserted inside [] / {})
    OCTAVE_TOKEN(Semi),        // ';' (possibly synthetic: a matrix row break from a newline)
    OCTAVE_TOKEN(Name),        // an identifier (also `end` inside an index)
    OCTAVE_TOKEN(StructElt),   // a field name after '.'
    OCTAVE_TOKEN(Number),
    OCTAVE_TOKEN(SqString),    // '...' (also a command-syntax argument: see `command_arg`)
    OCTAVE_TOKEN(DqString),    // "..."
    OCTAVE_TOKEN(Keyword),     // text is the keyword
    OCTAVE_TOKEN(Op),          // operators and brackets; text is the spelling
    OCTAVE_TOKEN(FcnHandle),   // @name (text is the name, dots allowed)
    OCTAVE_TOKEN(MetaQuery),   // ?pkg.Class
    OCTAVE_TOKEN(SuperclassRef),  // method@pkg.Class
    OCTAVE_TOKEN(FqIdent),     // a classdef superclass name
    OCTAVE_TOKEN(LexError),
};
#undef OCTAVE_TOKEN

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OctaveEndType {
    OCTAVE_END_NONE,
    OCTAVE_END_SIMPLE,
    OCTAVE_END_IF,
    OCTAVE_END_FOR,
    OCTAVE_END_PARFOR,
    OCTAVE_END_WHILE,
    OCTAVE_END_SWITCH,
    OCTAVE_END_TRYCATCH,
    OCTAVE_END_UNWIND,
    OCTAVE_END_FUNCTION,
    OCTAVE_END_CLASSDEF,
    OCTAVE_END_PROPERTIES,
    OCTAVE_END_METHODS,
    OCTAVE_END_EVENTS,
    OCTAVE_END_ENUMERATION,
    OCTAVE_END_ARGUMENTS,
    OCTAVE_END_SPMD,
} OctaveEndType;

bool octave_keyword(StrView s);
bool octave_reserved_keyword(StrView s);
OctaveEndType octave_end_type(StrView s);
const char *octave_end_type_name(OctaveEndType kind);
bool octave_space_tab(char c);
bool octave_ident_start(char c);
size_t octave_newline_len(StrView text, size_t pos);
bool octave_block_comment_at(StrView text, size_t pos, char brace, size_t *len);
size_t octave_line_comment_at(StrView text, size_t pos);
size_t octave_continuation_at(StrView text, size_t pos);
size_t octave_ident_len(StrView text, size_t pos);
size_t octave_qualified_ident_len(StrView text, size_t pos);
size_t octave_superclass_ref_len(StrView text, size_t pos);
size_t octave_number_len(StrView text, size_t pos);

typedef struct OctaveStringScan {
    size_t consumed;
    const char *error;
} OctaveStringScan;

OctaveStringScan octave_string_body(StrView text, size_t start, char quote, Str *decoded);

typedef struct OctaveLexCursor {
    size_t pos;
    int line, column, drift;
} OctaveLexCursor;

void octave_cursor_advance(OctaveLexCursor *cursor, StrView text, size_t count);

typedef struct OctaveTokenSpan {
    OctaveTokenKind kind;
    int begin, end;        // byte range in the original source
    int line, col;         // zero-based token start
    int after_line, after_col;  // Octave's one-based lexer position
    bool space_after, may_be_command, synthetic, command_arg;
} OctaveTokenSpan;

typedef struct OctaveTokenCounter {
    int count;
} OctaveTokenCounter;

typedef struct OctaveCommandArg {
    Str text;
    int begin, line, col;
    int depth;
} OctaveCommandArg;

OctaveTokenSpan octave_token_span(const OctaveLexCursor *cursor, size_t source_len, OctaveTokenKind kind);
OctaveTokenSpan octave_token_consume(OctaveLexCursor *cursor, StrView text, size_t source_len,
                                    OctaveTokenKind kind, size_t len);
OctaveTokenSpan octave_token_synthetic(OctaveLexCursor *cursor, size_t source_len, OctaveTokenKind kind);
OctaveTokenSpan octave_token_error(const OctaveLexCursor *cursor, size_t source_len, int line, int column);
void octave_command_arg_reset(OctaveCommandArg *arg);
void octave_command_arg_start(OctaveCommandArg *arg, const OctaveLexCursor *cursor, size_t source_len);
OctaveTokenSpan octave_command_arg_span(const OctaveCommandArg *arg, const OctaveLexCursor *cursor, size_t source_len);

typedef struct OctaveLexComment {
    int begin, end;      // byte range, excluding the last newline
    int line, end_line;  // zero-based line range
    bool block, full_line, continuation;
} OctaveLexComment;

typedef void (*OctaveCommentSink)(void *context, OctaveLexComment comment);

OctaveLexComment octave_comment_span(const OctaveLexCursor *cursor, size_t source_len,
                                     size_t begin, size_t end, int line, bool block, bool full_line, bool continuation);
bool octave_comments_scan(OctaveLexCursor *cursor, StrView text, size_t source_len, bool have_pending,
                          OctaveCommentSink emit, void *context, bool *trailing_space);
bool octave_continuation_scan(OctaveLexCursor *cursor, StrView text, size_t source_len, size_t len,
                              OctaveCommentSink emit, void *context);

typedef enum OctaveCommandAction {
    OCTAVE_COMMAND_APPEND, OCTAVE_COMMAND_SKIP, OCTAVE_COMMAND_CONTINUE, OCTAVE_COMMAND_FINISH,
    OCTAVE_COMMAND_LINE_END, OCTAVE_COMMAND_COMMENT, OCTAVE_COMMAND_SEPARATOR, OCTAVE_COMMAND_STRING,
} OctaveCommandAction;

typedef struct OctaveCommandStep {
    OctaveCommandAction action;
    size_t len;
    int depth_delta;
} OctaveCommandStep;

OctaveCommandStep octave_command_step(StrView text, size_t pos, int depth, bool has_argument);

typedef enum OctaveNest {
    OCTAVE_NEST_NONE, OCTAVE_NEST_BRACKET, OCTAVE_NEST_BRACE, OCTAVE_NEST_PAREN, OCTAVE_NEST_ANON_BODY,
} OctaveNest;

typedef enum OctaveLexMode {
    OCTAVE_LEX_INITIAL, OCTAVE_LEX_MATRIX, OCTAVE_LEX_COMMAND, OCTAVE_LEX_FQ_IDENT,
} OctaveLexMode;

typedef struct OctaveLexStacks {
    ARRAY(OctaveNest) nest;
    ARRAY(OctaveLexMode) modes;
    ARRAY(bool) object_index;
    ARRAY(bool) function_name;
    ARRAY(char) pending;
} OctaveLexStacks;

void octave_lex_stacks_init(OctaveLexStacks *stacks);
void octave_lex_stacks_free(OctaveLexStacks *stacks);
OctaveLexMode octave_lex_mode(const OctaveLexStacks *stacks);
void octave_lex_push_mode(OctaveLexStacks *stacks, OctaveLexMode mode);
void octave_lex_pop_mode(OctaveLexStacks *stacks);
OctaveNest octave_lex_nest(const OctaveLexStacks *stacks);
void octave_lex_push_nest(OctaveLexStacks *stacks, OctaveNest nest);
void octave_lex_pop_nest(OctaveLexStacks *stacks);
void octave_lex_push_index(OctaveLexStacks *stacks, bool index);
void octave_lex_pop_index(OctaveLexStacks *stacks);
bool octave_lex_index_front(const OctaveLexStacks *stacks);
bool octave_lex_inside_index(const OctaveLexStacks *stacks);
bool octave_lex_matrix_spacing(const OctaveLexStacks *stacks);
bool octave_lex_has_function_name(const OctaveLexStacks *stacks);
void octave_lex_begin_function_name(OctaveLexStacks *stacks);
void octave_lex_finish_function_name(OctaveLexStacks *stacks);
void octave_lex_pop_function_name(OctaveLexStacks *stacks);
void octave_lex_unput(OctaveLexStacks *stacks, char value);
char octave_lex_take_pending(OctaveLexStacks *stacks);

// Context shared with the parser as it consumes on-demand tokens.
typedef struct OctaveLexFeedback {
    bool at_bos;
    bool looking_for_object_index;
    bool looking_at_indirect_ref;
    bool looking_at_decl_list;
    bool looking_at_return_list;
    bool looking_at_parameter_list;
    bool looking_at_anon_fcn_args;
    bool parsing_anon_fcn_body;
    bool maybe_classdef_get_set_method;
    bool classdef_element_names_are_keywords;
    bool parsing_classdef_decl;
    bool parsing_classdef_superclass;
    bool arguments_is_keyword;
    bool reading_fcn_file, reading_classdef_file, reading_script_file;
    int looking_at_function_handle;
    int defining_fcn;
    int looping;
} OctaveLexFeedback;

typedef enum OctaveWordKind { OCTAVE_WORD_NAME, OCTAVE_WORD_FIELD, OCTAVE_WORD_KEYWORD } OctaveWordKind;
typedef struct OctaveWord {
    OctaveWordKind kind;
    bool may_be_command;
} OctaveWord;

void octave_token_count(OctaveTokenCounter *counter, OctaveLexFeedback *feedback, OctaveTokenKind kind, bool count);
OctaveWord octave_lex_word(OctaveLexFeedback *feedback, OctaveLexStacks *stacks, StrView word, bool first_token);

bool octave_binary_operator(StrView op);

typedef enum OctaveOperatorAction {
    OCTAVE_OPERATOR_ERROR, OCTAVE_OPERATOR_COMMAND, OCTAVE_OPERATOR_COMMA,
    OCTAVE_OPERATOR_SEPARATOR, OCTAVE_OPERATOR_DOT, OCTAVE_OPERATOR_EMIT,
} OctaveOperatorAction;

typedef struct OctaveOperatorStep {
    OctaveOperatorAction action;
    const char *spelling;
    size_t len;
} OctaveOperatorStep;

OctaveOperatorStep octave_operator_step(StrView text, size_t pos, bool may_be_command, bool previous_space,
                                        bool matrix_spacing, bool previous_op);

#ifdef __cplusplus
}
#endif

#endif
