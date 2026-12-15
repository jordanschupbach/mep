#ifndef MEP_CRYSTAL_LEX_TEXT_H
#define MEP_CRYSTAL_LEX_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/str.h"
#include "crystal_token.h"

#ifdef __cplusplus
extern "C" {
#endif

size_t crystal_utf8_encode(uint32_t codepoint, char out[4]);
size_t crystal_utf8_length(const char* text, size_t length);
/* Invalid sequences consume one byte and return that byte as the codepoint. */
int crystal_utf8_decode(const char* text, size_t length, size_t index, uint32_t* codepoint, bool* bad);

typedef void (*CrystalTextSink)(void* context, const char* text, size_t length);
void crystal_char_inspect(uint32_t codepoint, CrystalTextSink emit, void* context);
void crystal_string_inspect(const char* text, size_t length, CrystalTextSink emit, void* context);

bool crystal_ident_start(uint32_t c);
bool crystal_name_is_ident(const char* name, size_t length);
bool crystal_name_is_setter(const char* name, size_t length);
bool crystal_ident_part(uint32_t c);
bool crystal_ident_part_or_end(uint32_t c);
bool crystal_ident_uppercase(uint32_t c);
bool crystal_ident_keyword_prefix(const char* source, size_t length, size_t at);

typedef struct {
    CrystalTokenKind token;
    CrystalKeyword keyword;
    bool matched, consume_question;
} CrystalIdentMatch;
CrystalIdentMatch crystal_ident_match(const char* word, size_t length, uint32_t current, uint32_t next);

typedef struct {
    uint32_t (*advance)(void* context, bool columns);
    void (*newline)(void* context, bool continuation);
} CrystalSpaceOps;
typedef enum {
    CRYSTAL_SPACE_DONE,
    CRYSTAL_SPACE_UNKNOWN,
    CRYSTAL_SPACE_CONTINUATION_CR,
    CRYSTAL_SPACE_BARE_CR
} CrystalSpaceResult;
CrystalSpaceResult crystal_scan_space(uint32_t current, const CrystalSpaceOps* ops, void* context);
CrystalSpaceResult crystal_scan_newlines(uint32_t current, const CrystalSpaceOps* ops, void* context);

typedef uint32_t (*CrystalEscapeNext)(void* context);
const char* crystal_hex_escape(CrystalEscapeNext next, void* context, uint8_t* out);
const char* crystal_unicode_escape(CrystalEscapeNext next, void* context, bool braced,
                                   bool allow_spaces, uint32_t* out);

typedef uint8_t CrystalDelimiterKind;
enum {
    CRYSTAL_DELIMITER_STRING, CRYSTAL_DELIMITER_REGEX, CRYSTAL_DELIMITER_STRING_ARRAY,
    CRYSTAL_DELIMITER_SYMBOL_ARRAY, CRYSTAL_DELIMITER_COMMAND, CRYSTAL_DELIMITER_HEREDOC
};
typedef struct {
    CrystalTokenKind token;
    CrystalDelimiterKind kind;
    bool prefixed, allow_escapes;
} CrystalPercentToken;
uint32_t crystal_closing_delimiter(uint32_t open);
CrystalPercentToken crystal_percent_token(uint32_t current, uint32_t next);

enum { CRYSTAL_REGEX_IGNORE_CASE = 1, CRYSTAL_REGEX_MULTILINE = 6, CRYSTAL_REGEX_EXTENDED = 8 };
unsigned crystal_regex_options(uint32_t current, CrystalEscapeNext next, void* context, uint32_t* bad_option);

typedef struct {
    CrystalEscapeNext advance;
    uint32_t (*peek)(void* context);
    int (*column)(void* context);
} CrystalHeredocOps;
bool crystal_heredoc_end(const char* end, size_t length, uint32_t current,
                         const CrystalHeredocOps* ops, void* context, int* indent);

typedef struct {
    CrystalEscapeNext advance;
    int (*position)(void* context);
    CrystalTextSink emit;
} CrystalStringArrayOps;
bool crystal_scan_string_array(const char* source, uint32_t current, uint32_t nest, uint32_t end,
                                int* open_count, const CrystalStringArrayOps* ops, void* context);

typedef enum {
    CRYSTAL_STRING_EOF, CRYSTAL_STRING_CLOSE, CRYSTAL_STRING_NEST, CRYSTAL_STRING_ESCAPE,
    CRYSTAL_STRING_HASH, CRYSTAL_STRING_NEWLINE, CRYSTAL_STRING_TEXT
} CrystalStringPart;
CrystalStringPart crystal_string_part(uint32_t current, CrystalDelimiterKind kind, uint32_t nest, uint32_t end);
void crystal_scan_string_text(uint32_t current, CrystalDelimiterKind kind, uint32_t nest, uint32_t end,
                               CrystalEscapeNext next, void* context);
bool crystal_regex_unescaped(uint32_t c);
const char* crystal_simple_string_escape(uint32_t c);

enum { CRYSTAL_OPERATOR_HEREDOC = -1, CRYSTAL_OPERATOR_LEADING_DOT = -2 };
int crystal_fixed_operator(uint32_t current, CrystalEscapeNext advance, CrystalEscapeNext peek, void* context);

enum {
    CRYSTAL_OPERATOR_SIGNED_NUMBER = -3,
    CRYSTAL_OPERATOR_POSTFIX_SIGN = -4,
    CRYSTAL_OPERATOR_REGEX = -5,
    CRYSTAL_OPERATOR_SYMBOL = -6
};
int crystal_sign_operator(uint32_t sign, CrystalEscapeNext next, void* context);
int crystal_slash_operator(bool wants_name, bool slash_is_regex, bool wants_regex,
                           CrystalEscapeNext next, void* context);
int crystal_colon_operator(bool wants_symbol, CrystalEscapeNext next, void* context);

const char* crystal_operator_symbol(uint32_t c, CrystalEscapeNext next, void* context, bool* invalid);
uint32_t crystal_ident_run(uint32_t current, CrystalEscapeNext next, void* context);
bool crystal_ident_suffix(uint32_t current, uint32_t next, bool symbol);

typedef enum { CRYSTAL_COMMENT_SKIP, CRYSTAL_COMMENT_TOKEN, CRYSTAL_COMMENT_DOC } CrystalCommentAction;
CrystalCommentAction crystal_comment_action(bool doc_enabled, bool doc_position, bool comments_enabled);
size_t crystal_comment_line_length(const char* text, size_t length);
uint32_t crystal_scan_to_char(uint32_t current, uint32_t stop, CrystalEscapeNext next, void* context);
bool crystal_scan_location_number(uint32_t current, uint32_t delimiter, CrystalEscapeNext next,
                                   void* context, int* value);

typedef enum {
    CRYSTAL_MACRO_KEYWORD_NONE, CRYSTAL_MACRO_KEYWORD_ABSTRACT_DEF, CRYSTAL_MACRO_KEYWORD_BLOCK
} CrystalMacroKeyword;
CrystalMacroKeyword crystal_macro_keyword(uint32_t current, bool beginning_of_line,
                                           CrystalEscapeNext next, CrystalEscapeNext peek, void* context);

typedef struct {
    bool whitespace;
    int nest, control_nest;
    bool has_delimiter_state, beginning_of_line, yields, comment, has_heredocs;
} CrystalMacroLexState;
void crystal_macro_lex_state_init(CrystalMacroLexState* state);

typedef struct {
    CrystalDelimiterKind delimiter_kind;
    uint32_t nest, end;
    int open_count, heredoc_indent;
    bool allow_escapes;
    Str heredoc;
} CrystalDelimiterState;
void crystal_delimiter_init(CrystalDelimiterState* state, CrystalDelimiterKind kind,
                           uint32_t nest, uint32_t end, bool allow_escapes);
void crystal_delimiter_copy(CrystalDelimiterState* target, const CrystalDelimiterState* source);
void crystal_delimiter_move(CrystalDelimiterState* target, CrystalDelimiterState* source);
void crystal_delimiter_free(CrystalDelimiterState* state);
typedef ARRAY(CrystalDelimiterState) CrystalDelimiterArray;
void crystal_delimiter_array_free(CrystalDelimiterArray* array);
void crystal_delimiter_array_copy(CrystalDelimiterArray* target, const CrystalDelimiterArray* source);
void crystal_delimiter_array_push(CrystalDelimiterArray* array, const CrystalDelimiterState* delimiter);
bool crystal_delimiter_array_take(CrystalDelimiterArray* array, bool front, CrystalDelimiterState* delimiter);
typedef struct {
    CrystalDelimiterState delimiter;
    void* item;
} CrystalQueuedHeredoc;
typedef ARRAY(CrystalQueuedHeredoc) CrystalHeredocQueue;
void crystal_heredoc_queue_free(CrystalHeredocQueue* queue);
void crystal_heredoc_queue_copy(CrystalHeredocQueue* target, const CrystalHeredocQueue* source);
void crystal_heredoc_queue_push(CrystalHeredocQueue* queue, const CrystalDelimiterState* delimiter, void* item);
void crystal_heredoc_queue_reverse(CrystalHeredocQueue* queue);
bool crystal_heredoc_queue_take(CrystalHeredocQueue* queue, CrystalDelimiterState* delimiter, void** item);
bool crystal_delimiter_matches(const CrystalDelimiterState* state, uint32_t character, bool opening);

typedef struct {
    uint32_t (*advance)(void* context, bool check_line);
    uint32_t (*peek)(const void* context);
} CrystalMacroCursorOps;
int crystal_macro_escaped_control(const CrystalMacroCursorOps* ops, void* context);
typedef enum {
    CRYSTAL_MACRO_COMMENT_STOP, CRYSTAL_MACRO_COMMENT_LINE, CRYSTAL_MACRO_COMMENT_EOF
} CrystalMacroCommentEnd;
CrystalMacroCommentEnd crystal_macro_comment(uint32_t current, const CrystalMacroCursorOps* ops, void* context);

bool crystal_macro_end_or_enum(int* nest, int control_nest, bool* whitespace, bool* beginning_of_line,
                              const CrystalMacroCursorOps* ops, void* context);
bool crystal_macro_body_stops(uint32_t current, bool whitespace, bool delimiter,
                              const CrystalMacroCursorOps* ops, void* context);

void crystal_macro_plain_char(CrystalMacroLexState* state, CrystalDelimiterState* delimiter,
                              uint32_t current, const CrystalMacroCursorOps* ops, void* context);
bool crystal_macro_close_brace(CrystalMacroLexState* state, CrystalDelimiterState* delimiter, int* braces);

uint32_t crystal_macro_backslash(CrystalMacroLexState* state, const CrystalDelimiterState* delimiter,
                                 const CrystalMacroCursorOps* ops, void* context);
void crystal_macro_quote(CrystalMacroLexState* state, CrystalDelimiterState* delimiter, uint32_t quote);
typedef enum {
    CRYSTAL_MACRO_PERCENT_TEXT, CRYSTAL_MACRO_PERCENT_VAR, CRYSTAL_MACRO_PERCENT_DELIMITER
} CrystalMacroPercent;
CrystalMacroPercent crystal_macro_percent(CrystalMacroLexState* state, uint32_t next);

typedef struct {
    CrystalMacroCursorOps cursor;
    uint32_t (*current)(const void* context);
    int (*position)(const void* context);
    void (*line)(void* context);
    void (*comment_line)(void* context);
    bool (*take_heredoc)(void* context);
    bool (*end_heredoc)(void* context);
    bool (*start_heredoc)(void* context);
    void (*interpolation)(void* context, bool save);
    bool (*match_yield)(void* context);
    CrystalMacroKeyword (*keyword)(void* context, bool beginning_of_line);
} CrystalMacroBodyScanOps;
void crystal_macro_scan_body(CrystalMacroLexState* state, CrystalDelimiterState* delimiter, int* braces,
                             const CrystalMacroBodyScanOps* ops, void* context);

typedef struct {
    CrystalTokenKind kind;
    int start;
    bool escaped_percent, unterminated;
} CrystalMacroToken;
CrystalMacroToken crystal_macro_scan_token(CrystalMacroLexState* state, CrystalDelimiterState* delimiter,
    int* braces, const CrystalMacroBodyScanOps* ops, void* context);

typedef struct {
    int start, end;
    bool escapes;
} CrystalHeredocStart;
const char* crystal_heredoc_start(bool probe, uint32_t current, const CrystalMacroCursorOps* cursor,
                                 int (*position)(const void* context), void* context, CrystalHeredocStart* result);

const char* crystal_octal_escape(uint32_t first, CrystalEscapeNext next, CrystalEscapeNext peek,
                                 void* context, uint8_t* out);
const char* crystal_char_unicode_escape(CrystalEscapeNext next, CrystalEscapeNext peek, void* context,
                                        uint32_t* out);
const char* crystal_string_unicode_escape(CrystalEscapeNext next, CrystalEscapeNext peek, CrystalEscapeNext current,
                                          void* context, CrystalTextSink emit, void* output);

typedef struct {
    CrystalEscapeNext next, peek, current;
    void (*line)(void* context);
} CrystalLiteralEscapeOps;
const char* crystal_quoted_symbol(const CrystalLiteralEscapeOps* ops, void* context,
                                  CrystalTextSink emit, void* output, bool* unterminated);

typedef struct {
    uint32_t value, invalid_escape;
    const char* error;
    bool at_open;
} CrystalCharLiteral;
CrystalCharLiteral crystal_char_literal(CrystalEscapeNext next, CrystalEscapeNext peek, void* context);

typedef struct {
    const char* error;
    bool unterminated, continuation, invalid_escape;
} CrystalStringEscape;
CrystalStringEscape crystal_string_escape(const CrystalDelimiterState* delimiter, const CrystalLiteralEscapeOps* ops,
                                          void* context, CrystalTextSink emit, void* output);

typedef struct {
    CrystalLiteralEscapeOps escape;
    bool (*heredoc_end)(void* context);
    void (*newline)(void* context);
} CrystalStringTokenOps;
typedef struct {
    CrystalTokenKind kind;
    int nesting_delta;
    bool source_text;
    CrystalStringEscape escape;
} CrystalStringToken;
CrystalStringToken crystal_scan_string_token(const CrystalDelimiterState* delimiter, bool was_newline,
    const CrystalStringTokenOps* ops, void* context, CrystalTextSink emit, void* output);

typedef struct {
    CrystalEscapeNext current;
    int (*position)(void* context);
    bool (*pragma)(void* context);
    void (*capture)(void* context, int start);
    void (*doc)(void* context);
    void (*skip)(void* context);
    void (*comment)(void* context, int start);
} CrystalLexCommentOps;
bool crystal_scan_comments(bool docs, bool doc_position, bool comments, const CrystalLexCommentOps* ops, void* context);
bool crystal_comment_doc_position(CrystalTokenKind previous, bool was_doc);

typedef enum {
    CRYSTAL_LEX_EOF, CRYSTAL_LEX_SPACE, CRYSTAL_LEX_CONTINUATION, CRYSTAL_LEX_NEWLINE, CRYSTAL_LEX_CR,
    CRYSTAL_LEX_FIXED, CRYSTAL_LEX_SIGN, CRYSTAL_LEX_SLASH, CRYSTAL_LEX_PERCENT, CRYSTAL_LEX_SEMICOLON,
    CRYSTAL_LEX_COLON, CRYSTAL_LEX_CHAR, CRYSTAL_LEX_BACKTICK, CRYSTAL_LEX_STRING, CRYSTAL_LEX_AT,
    CRYSTAL_LEX_DOLLAR, CRYSTAL_LEX_NUMBER, CRYSTAL_LEX_KEYWORD_OR_IDENT, CRYSTAL_LEX_CONST,
    CRYSTAL_LEX_IDENT, CRYSTAL_LEX_UNKNOWN
} CrystalLexDispatch;
CrystalLexDispatch crystal_lex_dispatch(uint32_t current);

typedef struct {
    CrystalTokenKind kind;
    int value_start;
    bool has_value, invalid;
} CrystalSigilToken;
CrystalSigilToken crystal_scan_sigil(uint32_t sigil, int start, CrystalEscapeNext next,
                                     int (*position)(void* context), void* context);

typedef enum { CRYSTAL_LOC_SET, CRYSTAL_LOC_PUSH, CRYSTAL_LOC_POP } CrystalLocAction;
typedef struct {
    CrystalLocAction action;
    int line, column;
    const char* error;
} CrystalLocPragma;
typedef struct {
    CrystalEscapeNext current;
    CrystalEscapeNext plain_next;
    CrystalEscapeNext column_next;
    int (*position)(void* context);
    void (*advance_column)(void* context, int count);
} CrystalLocOps;
CrystalLocPragma crystal_scan_loc_pragma(uint32_t current, const CrystalLocOps* ops, void* context);

typedef struct {
    int pos_, cur_width_;
    uint32_t cur_;
    int line_number, column_number;
    bool stacked_;
    int stacked_line_number_, stacked_column_number_;
} CrystalLexCursor;
void crystal_lex_cursor_init(CrystalLexCursor* cursor);
bool crystal_lex_decode(CrystalLexCursor* cursor, const char* source, size_t size, int position);
uint32_t crystal_lex_peek(const CrystalLexCursor* cursor, const char* source, size_t size);
int crystal_lex_previous(const CrystalLexCursor* cursor, const char* source);
void crystal_lex_column(CrystalLexCursor* cursor, int delta);
void crystal_lex_line(CrystalLexCursor* cursor, int column);
bool crystal_lex_apply_location(CrystalLexCursor* cursor, CrystalLocPragma pragma);

typedef struct {
    Str str, doc, raw;
} CrystalTokenText;
void crystal_token_text_copy(CrystalTokenText* target, const CrystalTokenText* source);
void crystal_token_text_free(CrystalTokenText* text);

typedef struct {
    uint32_t ch;
    int line_number, column_number, start;
    bool passed_backslash_newline, has_doc, invalid_escape, has_location;
    int override_line, override_column;
} CrystalTokenMetadata;
void crystal_token_reset(CrystalTokenMetadata* token, CrystalTokenText* text, CrystalTokenKind previous,
                         int line, int column);
void crystal_token_copy_value(CrystalTokenMetadata* target, CrystalTokenText* target_text,
                              const CrystalTokenMetadata* source, const CrystalTokenText* source_text);

void crystal_lex_delimited_space(CrystalLexCursor* cursor, bool macro, CrystalEscapeNext next, void* context);
typedef enum {
    CRYSTAL_LEX_SKIP_SPACE, CRYSTAL_LEX_SKIP_LINES, CRYSTAL_LEX_SKIP_STATEMENT
} CrystalLexSkipMode;
void crystal_lex_skip_tokens(CrystalLexSkipMode mode, CrystalTokenKind current,
                             CrystalTokenKind (*next)(void* context), void* context);

typedef struct {
    CrystalTokenKind kind;
    CrystalDelimiterKind delimiter;
    uint32_t open, close, prefix;
    bool escapes;
} CrystalQuoteToken;
CrystalQuoteToken crystal_scan_quote(uint32_t current, bool method_name, CrystalEscapeNext next,
                                     CrystalEscapeNext peek, void* context);
typedef enum {
    CRYSTAL_LEX_LINE_SPACE, CRYSTAL_LEX_LINE_CONTINUED, CRYSTAL_LEX_LINE_BREAK,
    CRYSTAL_LEX_LINE_INVALID_CR, CRYSTAL_LEX_LINE_INVALID_ESCAPE
} CrystalLexLineAction;
CrystalLexLineAction crystal_lex_line_token(CrystalLexCursor* cursor, CrystalEscapeNext next, void* context);

typedef struct {
    CrystalTokenKind kind;
    CrystalKeyword keyword;
    bool has_text, keep_regex_flags;
} CrystalIdentifierToken;
CrystalIdentifierToken crystal_scan_identifier(CrystalLexDispatch dispatch, StrView source, CrystalLexCursor* cursor,
    CrystalEscapeNext next, CrystalEscapeNext peek, void* context);

typedef enum {
    CRYSTAL_OPERATOR_DIRECT, CRYSTAL_OPERATOR_OPEN_HEREDOC, CRYSTAL_OPERATOR_OPEN_REGEX,
    CRYSTAL_OPERATOR_OPEN_SYMBOL, CRYSTAL_OPERATOR_SCAN_SIGNED, CRYSTAL_OPERATOR_ERROR
} CrystalOperatorAction;
typedef struct {
    CrystalTokenKind kind;
    CrystalOperatorAction action;
    const char* error;
    bool negative, at_start;
} CrystalOperatorToken;
CrystalOperatorToken crystal_scan_operator(CrystalLexDispatch dispatch, uint32_t current, bool method_name,
    bool slash_regex, bool wants_regex, bool wants_symbol, CrystalEscapeNext next, CrystalEscapeNext peek, void* context);

typedef struct {
    CrystalTokenKind (*token)(void* context);
    void (*text)(void* context);
    void (*interpolation)(void* context);
    void (*finish)(void* context);
} CrystalDelimiterParseOps;
bool crystal_parse_delimiter_parts(const CrystalDelimiterParseOps* ops, void* context);
const char* crystal_unterminated_delimiter(CrystalDelimiterKind kind);

typedef enum {
    CRYSTAL_HEREDOC_INDENT_OK, CRYSTAL_HEREDOC_INDENT_SHORT, CRYSTAL_HEREDOC_INDENT_INVALID
} CrystalHeredocIndent;
CrystalHeredocIndent crystal_trim_heredoc_indent(StrView line, size_t indent, bool interpolation, StrView* trimmed);

typedef struct {
    StrView text;
    void* node;
    int line;
    bool is_string;
} CrystalHeredocInput;
typedef struct {
    Str text;
    void* node;
    bool is_string;
} CrystalHeredocPiece;
typedef ARRAY(CrystalHeredocPiece) CrystalHeredocPieces;
typedef CrystalHeredocInput (*CrystalHeredocRead)(void* context, size_t index);
bool crystal_assemble_heredoc(size_t count, size_t indent, CrystalHeredocRead read, void* context,
                              CrystalHeredocPieces* pieces, int* error_line);
void crystal_free_heredoc_pieces(CrystalHeredocPieces* pieces);
void crystal_collect_literal_text(Str* out, size_t count, CrystalHeredocRead read, void* context);
void crystal_collect_heredoc_text(Str* out, const CrystalHeredocPieces* pieces);

#ifdef __cplusplus
}
#endif

#endif
