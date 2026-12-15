#ifndef MEP_CSHARP_LEXER_CURSOR_H
#define MEP_CSHARP_LEXER_CURSOR_H

#include "csharp_syntax_kind_facts.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uchar.h>

#define CS_LEXER_INVALID_CHARACTER UINT16_MAX

typedef struct {
    const char16_t* text;
    int length;
    int position;
} CsLexerCursor;

static inline void cs_lexer_cursor_init(CsLexerCursor* cursor, const char16_t* text, int length) {
    cursor->text = text;
    cursor->length = length;
    cursor->position = 0;
}

static inline bool cs_lexer_at_end(const CsLexerCursor* cursor) {
    return cursor->position >= 0 && cursor->position >= cursor->length;
}

static inline void cs_lexer_advance(CsLexerCursor* cursor, int width) {
    cursor->position += width;
}

static inline char16_t cs_lexer_peek(const CsLexerCursor* cursor, int delta) {
    const int position = cursor->position + delta;
    return position >= 0 && position < cursor->length ? cursor->text[position]
                                                            : CS_LEXER_INVALID_CHARACTER;
}

static inline char16_t cs_lexer_previous(const CsLexerCursor* cursor) {
    return cursor->position > 0 ? cs_lexer_peek(cursor, -1) : CS_LEXER_INVALID_CHARACTER;
}

static inline char16_t cs_lexer_next(CsLexerCursor* cursor) {
    const char16_t character = cs_lexer_peek(cursor, 0);
    if (character != CS_LEXER_INVALID_CHARACTER || !cs_lexer_at_end(cursor)) cs_lexer_advance(cursor, 1);
    return character;
}

static inline bool cs_lexer_try_advance(CsLexerCursor* cursor, char16_t character) {
    if (cs_lexer_peek(cursor, 0) != character) return false;
    cs_lexer_advance(cursor, 1);
    return true;
}

static inline int cs_lexer_newline_width(char16_t current, char16_t next) {
    return current == '\r' && next == '\n' ? 2 : 1;
}

static inline bool cs_lexer_advance_if_matches(CsLexerCursor* cursor, const char16_t* desired, int length) {
    for (int i = 0; i < length; ++i) {
        if (cs_lexer_peek(cursor, i) != desired[i]) return false;
    }
    cs_lexer_advance(cursor, length);
    return true;
}

#ifdef __cplusplus
extern "C" {
#endif

enum { CS_LEXER_CONFLICT_MARKER_WIDTH = 7 };

bool cs_lexer_scan_whitespace(CsLexerCursor* cursor);
int cs_lexer_scan_newline(CsLexerCursor* cursor);
void cs_lexer_scan_newlines(CsLexerCursor* cursor);
void cs_lexer_scan_line(CsLexerCursor* cursor, bool stop_on_invalid);
bool cs_lexer_scan_block_comment(CsLexerCursor* cursor, char16_t delimiter);
bool cs_lexer_is_conflict_marker(const CsLexerCursor* cursor);
bool cs_lexer_scan_conflict_body(CsLexerCursor* cursor, bool at_second_middle_marker);

/* Reports string literals before consumption so the shared string scanner can read them. */
CsSyntaxKind cs_lexer_scan_directive_token(CsLexerCursor* cursor);
typedef enum {
    CS_LEXER_TOKEN_FIXED, CS_LEXER_TOKEN_LITERAL, CS_LEXER_TOKEN_NUMBER, CS_LEXER_TOKEN_DOT,
    CS_LEXER_TOKEN_AT, CS_LEXER_TOKEN_INTERPOLATED, CS_LEXER_TOKEN_ESCAPE, CS_LEXER_TOKEN_IDENTIFIER,
    CS_LEXER_TOKEN_END, CS_LEXER_TOKEN_INVALID
} CsLexerTokenRoute;

CsLexerTokenRoute cs_lexer_syntax_token(CsLexerCursor* cursor, int lexeme_start, bool debugger, CsSyntaxKind* fixed);
typedef enum {
    CS_LEXER_NUMBER_INTEGER, CS_LEXER_NUMBER_SINGLE, CS_LEXER_NUMBER_DOUBLE, CS_LEXER_NUMBER_DECIMAL
} CsLexerNumberKind;
typedef struct {
    CsLexerNumberKind kind;
    bool hexadecimal;
    bool binary;
    bool unsigned_suffix;
    bool long_suffix;
    bool misplaced_underscore;
    bool debugger_identifier;
} CsLexerNumber;

bool cs_lexer_scan_number(CsLexerCursor* cursor, bool debugger, void* context,
                          void (*append)(void*, char16_t), void (*invalid_exponent)(void*), CsLexerNumber* result);
typedef enum {
    CS_LEXER_INT32, CS_LEXER_UINT32, CS_LEXER_INT64, CS_LEXER_UINT64
} CsLexerIntegerKind;

bool cs_lexer_huge_magnitude(const char* text, size_t length);
bool cs_lexer_parse_decimal(const char* text, size_t length, uint32_t* high_out, uint64_t* low_out, int* scale_out);
enum { CS_LEXER_NUMBER_TEXT_CAPACITY = 64 };
size_t cs_lexer_format_decimal(uint32_t high, uint64_t low, int scale, char* output);
size_t cs_lexer_format_real(const char* scientific, size_t length, bool single, char* output);
bool cs_lexer_parse_uint64(CsFactText text, bool hexadecimal, bool binary, uint64_t* result);
CsLexerIntegerKind cs_lexer_integer_kind(uint64_t value, bool unsigned_suffix, bool long_suffix);
CsSyntaxKind cs_lexer_keyword(CsFactText spelling);
CsSyntaxKind cs_lexer_identifier_kind(CsFactText spelling, bool directive, bool escaped_or_verbatim,
                                     CsSyntaxKind* contextual);
bool cs_lexer_scan_ascii_identifier(CsLexerCursor* cursor, bool xml_attribute);
typedef struct {
    bool (*is_escape)(void* context);
    char16_t (*peek_escape)(void* context, char16_t* surrogate);
    void (*consume_escape)(void* context);
    void (*append)(void* context, char16_t character);
} CsLexerIdentifierOps;

typedef struct {
    int at_count;
    bool escaped;
    bool object_address;
} CsLexerIdentifier;

void cs_lexer_scan_identifier(CsLexerCursor* cursor, bool debugger, const CsLexerIdentifierOps* ops,
                              void* context, CsLexerIdentifier* result);
typedef struct {
    bool (*entity)(void* context, char16_t* decoded, char16_t* surrogate);
    char16_t (*escape)(void* context, char16_t* surrogate);
    void (*append)(void* context, char16_t character);
} CsLexerCrefIdentifierOps;

bool cs_lexer_scan_cref_identifier(CsLexerCursor* cursor, bool first, const CsLexerCrefIdentifierOps* ops,
                                   void* context);
bool cs_lexer_valid_object_address(CsFactText digits);
typedef enum {
    CS_LEXER_STRING_NONE, CS_LEXER_STRING_VERBATIM, CS_LEXER_STRING_INTERPOLATED
} CsLexerStringPrefix;
CsLexerStringPrefix cs_lexer_string_prefix(const CsLexerCursor* cursor);
void cs_lexer_consume_whitespace(CsLexerCursor* cursor);
typedef struct {
    char16_t (*escape)(void* context, char16_t* surrogate);
    void (*append)(void* context, char16_t character);
} CsLexerLiteralOps;

typedef struct {
    CsSyntaxKind kind;
    size_t decoded_length;
    bool terminated;
} CsLexerLiteral;

typedef enum { CS_LEXER_ESCAPE_SIMPLE, CS_LEXER_ESCAPE_UNICODE, CS_LEXER_ESCAPE_INVALID } CsLexerEscapeKind;
CsLexerEscapeKind cs_lexer_scan_escape(CsLexerCursor* cursor, char16_t* decoded);
void cs_lexer_scan_verbatim(CsLexerCursor* cursor, void (*append)(void*, char16_t), void* context,
                            int* prefix_width, CsLexerLiteral* result);

typedef enum {
    CS_LEXER_INTERPOLATED_NORMAL, CS_LEXER_INTERPOLATED_VERBATIM,
    CS_LEXER_INTERPOLATED_SINGLE_RAW, CS_LEXER_INTERPOLATED_MULTI_RAW
} CsLexerInterpolatedKind;
typedef enum {
    CS_LEXER_OPEN_OK, CS_LEXER_OPEN_MISSING, CS_LEXER_OPEN_AT_SEQUENCE, CS_LEXER_OPEN_TOO_FEW_QUOTES
} CsLexerOpenIssue;
typedef struct {
    CsLexerInterpolatedKind kind;
    int dollars;
    int quotes;
    CsLexerOpenIssue issue;
    int error_start;
    int error_width;
} CsLexerInterpolatedOpen;

typedef enum {
    CS_LEXER_CLOSE_OK, CS_LEXER_CLOSE_UNTERMINATED, CS_LEXER_CLOSE_RAW_UNTERMINATED,
    CS_LEXER_CLOSE_EXCESS_QUOTES, CS_LEXER_CLOSE_OWN_LINE
} CsLexerCloseIssue;
typedef struct {
    CsLexerCloseIssue issue;
    int error_start;
    int error_width;
} CsLexerInterpolatedClose;

typedef struct {
    bool (*recovering)(void* context);
    void (*brace)(void* context, bool opening);
    char16_t (*escape)(void* context);
    void (*diagnose)(void* context, int start, int width, char16_t escaped_brace);
} CsLexerInterpolatedContentOps;
void cs_lexer_scan_interpolated_content(CsLexerCursor* cursor, CsLexerInterpolatedKind kind, int quotes,
                                        bool interpolated, const CsLexerInterpolatedContentOps* ops, void* context);

typedef enum {
    CS_LEXER_BRACE_UNESCAPED, CS_LEXER_BRACE_RAW_CLOSE_EXCESS, CS_LEXER_BRACE_RAW_OPEN_EXCESS,
    CS_LEXER_BRACE_UNCLOSED, CS_LEXER_BRACE_RAW_CLOSE_SHORT
} CsLexerBraceIssue;
typedef struct {
    void (*hole)(void* context, int* colon_start, int* colon_end);
    void (*diagnose)(void* context, CsLexerBraceIssue issue, int start, int width);
    void (*record)(void* context, int open_start, int open_end, int colon_start, int colon_end,
                   int close_start, int close_end);
} CsLexerBraceOps;
void cs_lexer_scan_interpolated_brace(CsLexerCursor* cursor, CsLexerInterpolatedKind kind, int dollars,
                                      bool opening, const CsLexerBraceOps* ops, void* context);

typedef enum { CS_LEXER_HOLE_EXPECTED, CS_LEXER_HOLE_UNEXPECTED, CS_LEXER_HOLE_ESCAPED } CsLexerHoleIssue;
typedef struct {
    bool (*recovering)(void* context);
    void (*nested_string)(void* context, bool prefixed);
    char16_t (*escape)(void* context);
    void (*diagnose)(void* context, CsLexerHoleIssue issue, int start, char16_t argument);
} CsLexerHoleOps;
void cs_lexer_scan_interpolated_hole(CsLexerCursor* cursor, CsLexerInterpolatedKind kind, char16_t ending,
                                     bool format_allowed, const CsLexerHoleOps* ops, void* context,
                                     int* colon_start, int* colon_end);

typedef struct {
    void (*open_issue)(void* context, const CsLexerInterpolatedOpen* opener);
    void (*content)(void* context, CsLexerInterpolatedKind kind, int dollars, int quotes);
    void (*close_issue)(void* context, const CsLexerInterpolatedClose* closer);
} CsLexerInterpolatedOps;
typedef struct {
    CsLexerInterpolatedKind kind;
    int open_start;
    int open_end;
    int close_start;
    int close_end;
} CsLexerInterpolatedRanges;
void cs_lexer_scan_interpolated(CsLexerCursor* cursor, bool interpolated, const CsLexerInterpolatedOps* ops,
                                void* context, CsLexerInterpolatedRanges* result);

CsSyntaxKind cs_lexer_scan_raw_literal(CsLexerCursor* cursor, bool directive);
bool cs_lexer_scan_utf8_suffix(CsLexerCursor* cursor);
void cs_lexer_scan_literal(CsLexerCursor* cursor, bool directive, const CsLexerLiteralOps* ops,
                           void* context, CsLexerLiteral* result);
int cs_lexer_scan_run(CsLexerCursor* cursor, char16_t character);
bool cs_lexer_recover_unexpected(CsLexerCursor* cursor, bool escaped, int* bad_token_count);
void cs_lexer_escape_nonprintable(CsFactText text, void (*append)(void* context, char16_t ch), void* context);
bool cs_lexer_is_unicode_escape(const CsLexerCursor* cursor);
char16_t cs_lexer_scan_unicode_escape(CsLexerCursor* cursor, bool peek, char16_t* surrogate, bool* invalid);
char16_t cs_lexer_utf32_to_chars(uint32_t point, char16_t* surrogate);
typedef enum {
    CS_LEXER_XML_START, CS_LEXER_XML_EXTERIOR, CS_LEXER_XML_INTERIOR, CS_LEXER_XML_END
} CsLexerXmlLocation;
typedef struct {
    CsLexerXmlLocation location;
    int exterior_end;
    bool separate_closing;
} CsLexerXmlExterior;
void cs_lexer_scan_xml_exterior(CsLexerCursor* cursor, CsLexerXmlLocation location, bool delimited,
                                 CsLexerXmlExterior* result);
void cs_lexer_scan_xml_leading(const CsLexerCursor* cursor, void* context, bool (*scan_exterior)(void*),
                               void (*emit_whitespace)(void*, bool newline));
bool cs_lexer_xml_match(CsLexerCursor* cursor, char16_t expected);
typedef struct {
    CsSyntaxKind kind;
    char16_t decoded;
    bool literal_less_than;
    bool punctuation;
    bool extra_dot;
} CsLexerCrefToken;
void cs_lexer_scan_cref_token(CsLexerCursor* cursor, bool end, char16_t quote, CsLexerCrefToken* result);
typedef enum {
    CS_LEXER_CREF_AT, CS_LEXER_CREF_AT_ENTITY, CS_LEXER_CREF_ENTITY,
    CS_LEXER_CREF_UNEXPECTED, CS_LEXER_CREF_INVALID_XML
} CsLexerCrefRecovery;
CsLexerCrefRecovery cs_lexer_recover_cref_token(CsLexerCursor* cursor, char16_t decoded);
CsSyntaxKind cs_lexer_scan_xml_character(CsLexerCursor* cursor, bool end, char16_t* character);
CsSyntaxKind cs_lexer_scan_xml_tag_start(CsLexerCursor* cursor);
typedef enum {
    CS_LEXER_XML_TEXT, CS_LEXER_XML_ATTRIBUTE, CS_LEXER_XML_CDATA, CS_LEXER_XML_COMMENT, CS_LEXER_XML_INSTRUCTION,
    CS_LEXER_XML_TAG
} CsLexerXmlTextMode;
typedef struct {
    CsSyntaxKind kind;
    bool invalid_text;
    bool unexpected_cdata_end;
} CsLexerXmlToken;
void cs_lexer_scan_xml_token(CsLexerCursor* cursor, CsLexerXmlTextMode mode, bool end, bool delimited,
                              char16_t quote, CsLexerXmlToken* result);
CsSyntaxKind cs_lexer_scan_xml_section(CsLexerCursor* cursor, CsLexerXmlTextMode mode, bool end, bool delimited);
bool cs_lexer_scan_xml_text(CsLexerCursor* cursor, CsLexerXmlTextMode mode, bool delimited, char16_t quote);
void cs_lexer_scan_xml_name(CsLexerCursor* cursor);
bool cs_lexer_xml_name_start(char16_t ch);
bool cs_lexer_xml_name_part(char16_t ch);
bool cs_lexer_xml_character(uint32_t point);
typedef enum {
    CS_LEXER_ENTITY_OK, CS_LEXER_ENTITY_UNKNOWN, CS_LEXER_ENTITY_INVALID_NUMERIC,
    CS_LEXER_ENTITY_INVALID_UNICODE, CS_LEXER_ENTITY_SPACE, CS_LEXER_ENTITY_INVALID_TOKEN
} CsLexerXmlEntityIssue;
typedef struct {
    char16_t decoded[2];
    size_t length;
    CsLexerXmlEntityIssue issue;
    CsFactText name;
    char16_t argument;
} CsLexerXmlEntity;
void cs_lexer_scan_xml_entity(CsLexerCursor* cursor, CsLexerXmlEntity* result);
bool cs_lexer_try_xml_entity(CsLexerCursor* cursor, char16_t* decoded, char16_t* surrogate);
bool cs_lexer_scan_disabled(CsLexerCursor* cursor, bool allow_directives);
typedef enum {
    CS_LEXER_TRIVIA_NONE, CS_LEXER_TRIVIA_COMMENT, CS_LEXER_TRIVIA_NEWLINE, CS_LEXER_TRIVIA_SPACE
} CsLexerDirectiveTrivia;
CsLexerDirectiveTrivia cs_lexer_directive_trivia(const CsLexerCursor* cursor);
void cs_lexer_scan_directive_trivia(CsLexerCursor* cursor, bool include_newline, void* context,
                                    CsLexerDirectiveTrivia (*scan)(void*), void (*append)(void*));

typedef enum {
    CS_LEXER_SYNTAX_SPACE, CS_LEXER_SYNTAX_NEWLINE, CS_LEXER_SYNTAX_LINE_COMMENT,
    CS_LEXER_SYNTAX_BLOCK_COMMENT, CS_LEXER_SYNTAX_RAZOR_COMMENT, CS_LEXER_SYNTAX_LINE_DOC,
    CS_LEXER_SYNTAX_BLOCK_DOC, CS_LEXER_SYNTAX_DIRECTIVE, CS_LEXER_SYNTAX_MISPLACED_DIRECTIVE,
    CS_LEXER_SYNTAX_CONFLICT
} CsLexerSyntaxTrivia;
typedef struct {
    void (*start)(void* context);
    void (*emit)(void* context, CsLexerSyntaxTrivia trivia);
} CsLexerTriviaOps;
void cs_lexer_scan_syntax_trivia(CsLexerCursor* cursor, bool trailing, bool allow_directives,
                                 bool suppress_docs, const CsLexerTriviaOps* ops, void* context);

typedef struct {
    void (*leading)(void* context, bool following_token);
    CsSyntaxKind (*scan)(void* context, bool directive);
    void (*trailing)(void* context, bool directive, bool include_newline);
    void* (*finish)(void* context);
} CsLexerTokenOps;
typedef enum {
    CS_LEXER_FORM_ENCODED,
    CS_LEXER_FORM_IDENTIFIER,
    CS_LEXER_FORM_NUMERIC,
    CS_LEXER_FORM_INTERPOLATED,
    CS_LEXER_FORM_STRING,
    CS_LEXER_FORM_CHARACTER,
    CS_LEXER_FORM_XML_NEWLINE,
    CS_LEXER_FORM_XML_TEXT,
    CS_LEXER_FORM_XML_ENTITY,
    CS_LEXER_FORM_FIXED,
    CS_LEXER_FORM_SOURCE,
    CS_LEXER_FORM_BAD
} CsLexerTokenForm;
CsLexerTokenForm cs_lexer_token_form(CsSyntaxKind kind, bool encoded_text);

void* cs_lexer_lex_token(const CsLexerTokenOps* ops, void* context, bool directive, bool following_token);

#ifdef __cplusplus
}
#endif

#endif
