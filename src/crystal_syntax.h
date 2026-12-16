#pragma once

// Port of Crystal 1.19's syntax/token.cr and syntax/lexer.cr.
// Copyright 2012-2026 Manas Technology Solutions. Apache-2.0.
// Positions use 1-based lines and character columns. Token text borrows
// the input or its parse arena, so a lookahead can save a token by value.
#include "base/arena_array.h"
#include "crystal_lex_text.h"

typedef struct {
    int line, column;
} CrLocation;
typedef ARRAY(StrView) CrStrings;
typedef struct {
    CrystalMacroLexState state;
    CrystalDelimiterState delimiter_state;
    CrystalDelimiterArray heredocs;
} CrMacro;
typedef enum { CR_NONE, CR_CHAR, CR_STRING, CR_KEYWORD } CrValueKind;
typedef struct {
    CrystalTokenKind type;
    CrValueKind vkind;
    CrystalKeyword kw;
    CrystalNumberKind number_kind;
    CrystalDelimiterState delimiter_state;
    CrMacro macro_state;
    uint32_t ch;
    int line_number, column_number, start;
    bool passed_backslash_newline, has_doc, invalid_escape, has_location;
    int override_line, override_column;
    StrView str, doc, raw;
} CrToken;
typedef struct {
    StrView message;
    int line, column, size;
} CrError;
typedef struct CrLexer {
    Arena *arena;
    StrView src;
    CrystalLexCursor cursor;
    CrToken token, temp_token;
    CrError error;
    bool doc_enabled, comments_enabled, count_whitespace, wants_raw, slash_is_regex, wants_def_or_macro_name,
        wants_symbol;
    bool wants_regex, comment_is_doc, has_token_end_location;
    CrLocation token_end_location;
    CrStrings warnings;
    CrStrings *comment_sink;
    CrystalHeredocQueue heredocs;
    CrystalDelimiterArray delimiter_stack;
    int macro_curly_count;
    void (*on_newline)(struct CrLexer *);
} CrLexer;

static inline CrLocation cr_location(CrToken t) {
    return t.has_location ? (CrLocation){t.override_line, t.override_column}
                          : (CrLocation){t.line_number, t.column_number};
}
static inline bool cr_keyword(CrToken t) { return t.type == CRYSTAL_TOK_IDENT && t.vkind == CR_KEYWORD; }
static inline bool cr_is_keyword(CrToken t, CrystalKeyword k) { return cr_keyword(t) && t.kw == k; }
static inline bool cr_heredoc(CrystalDelimiterState d) { return d.delimiter_kind == CRYSTAL_DELIMITER_HEREDOC; }
static inline StrView cr_range(const CrLexer *l, int start, int end) {
    return sv_sub(l->src, (size_t)start, (size_t)(end - start));
}
static inline StrView cr_since(const CrLexer *l, int start) { return cr_range(l, start, l->cursor.pos_); }
static inline uint32_t cr_peek(const CrLexer *l) { return crystal_lex_peek(&l->cursor, l->src.ptr, l->src.len); }
static inline StrView cr_keep(Arena *a, StrView text) {
    return sv_make(arena_strndup(a, text.ptr ? text.ptr : "", text.len), text.len);
}
static inline StrView cr_take(Arena *a, Str *text) {
    StrView s = cr_keep(a, str_view(text));
    str_free(text);
    return s;
}
StrView cr_join(Arena *a, const StrView *parts, size_t count);
#define cr_concat(a, ...) cr_join(a, (StrView[]){__VA_ARGS__}, sizeof((StrView[]){__VA_ARGS__}) / sizeof(StrView))
StrView cr_encode(Arena *a, uint32_t c);
StrView cr_char_inspect(Arena *a, uint32_t c);
StrView cr_string_inspect(Arena *a, StrView text);
StrView cr_value(Arena *a, CrToken t);
StrView cr_spelling(Arena *a, CrToken t);
void cr_copy_token(CrToken *dest, CrToken source);
CrMacro cr_macro(void);
CrystalDelimiterState cr_delimiter(CrystalDelimiterKind kind, uint32_t nest, uint32_t end, bool escapes);
void cr_lexer_init(CrLexer *l, Arena *a, StrView source);
void cr_fail(CrLexer *l, StrView message, int line, int column, int size);
void cr_decode(CrLexer *l, int pos);
uint32_t cr_next_char(CrLexer *l);
uint32_t cr_advance(void *data);
void cr_previous(CrLexer *l);
CrLocation cr_token_end(CrLexer *l);
CrToken *cr_next(CrLexer *l);
CrToken *cr_next_no_symbol(CrLexer *l);
void cr_skip(CrLexer *l, CrystalLexSkipMode mode);
void cr_next_skip(CrLexer *l, CrystalLexSkipMode mode);
CrToken *cr_next_string(CrLexer *l, CrystalDelimiterState delimiter);
CrToken *cr_next_array(CrLexer *l);
CrToken *cr_next_macro(CrLexer *l, CrMacro macro, bool skip_whitespace);
StrView cr_skip_macro_space(CrLexer *l);
uint32_t cr_advance_raw(void *data);
