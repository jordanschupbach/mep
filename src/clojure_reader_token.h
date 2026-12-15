#ifndef MEP_CLOJURE_READER_TOKEN_H
#define MEP_CLOJURE_READER_TOKEN_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

bool clj_reader_is_ws(char c);
bool clj_reader_is_terminating(char c);
bool clj_reader_is_digit(char c);
bool clj_reader_is_macro(char c);
bool clj_reader_is_closer(char c);
int clj_reader_digit_value(char c);
size_t clj_reader_skip_ws(StrView source, size_t at);
size_t clj_reader_token_end(StrView source, size_t at, bool number);
void clj_reader_line_col(const size_t *starts, size_t count, size_t offset, int *line, int *column);
bool clj_reader_match_symbol(StrView token);
/* Returns an owned error message, or an empty string for a valid number. */
Str clj_reader_number_error(StrView token);

typedef enum CljForm {
    CLJ_FORM_EOF, CLJ_FORM_COMMENT, CLJ_FORM_CLOSER, CLJ_FORM_LIST, CLJ_FORM_VECTOR,
    CLJ_FORM_MAP, CLJ_FORM_STRING, CLJ_FORM_QUOTE, CLJ_FORM_SYNTAX_QUOTE, CLJ_FORM_UNQUOTE,
    CLJ_FORM_UNQUOTE_SPLICING, CLJ_FORM_DEREF, CLJ_FORM_META, CLJ_FORM_CHARACTER,
    CLJ_FORM_NUMBER, CLJ_FORM_ARG, CLJ_FORM_ATOM, CLJ_FORM_VAR, CLJ_FORM_READ_EVAL,
    CLJ_FORM_REGEX, CLJ_FORM_FN, CLJ_FORM_SET, CLJ_FORM_UNREADABLE, CLJ_FORM_DISCARD,
    CLJ_FORM_READ_COND, CLJ_FORM_NS_MAP, CLJ_FORM_SYMBOLIC, CLJ_FORM_TAGGED
} CljForm;

typedef struct CljFormStart {
    CljForm form;
    size_t width;
} CljFormStart;

CljFormStart clj_reader_form_start(StrView source, size_t at, bool in_fn);
bool clj_reader_column_zero_definition(StrView source, size_t at, size_t open, size_t top);
size_t clj_reader_skip_nested(StrView source, size_t at);

typedef void (*CljLiteralError)(void *ctx, size_t start, size_t end, const char *code, StrView message);
/* The cursor starts at the opening quote or backslash. */
Str clj_reader_string(StrView source, size_t *cursor, CljLiteralError emit, void *ctx);
void clj_reader_regex(StrView source, size_t *cursor, CljLiteralError emit, void *ctx);
bool clj_reader_character(StrView source, size_t *cursor, CljLiteralError emit, void *ctx);

typedef struct CljCloser CljCloser;

enum { CLJ_READ_EOF = -1, CLJ_READ_CLOSER = -2, CLJ_READ_NOTHING = -3 };

typedef struct CljReaderNesting {
    const CljCloser *closers;
    size_t top_start;
    int depth;
    bool recover_col0;
    bool eof_in_collection;
    bool unwinding;
} CljReaderNesting;

typedef struct CljReaderHooks {
    void *ctx;
    int (*read_one)(void *ctx);
    void (*adopt)(void *ctx, int parent, int child);
    bool (*check_feature)(void *ctx, int parent, int child);
    int (*line_of)(void *ctx, size_t offset);
    CljLiteralError error;
} CljReaderHooks;

void clj_reader_run(StrView source, size_t *cursor, const CljReaderHooks *hooks,
                    void (*emit_top)(void *ctx, int node));
int clj_reader_operand(CljReaderNesting *nesting, int max_depth, StrView source, const size_t *cursor,
                        size_t start, size_t width, const CljReaderHooks *hooks);
void clj_reader_collection(CljReaderNesting *nesting, int max_depth, StrView source, size_t *cursor,
                           size_t start, size_t width, char close, int node, bool conditional,
                           const CljReaderHooks *hooks);

#ifdef __cplusplus
}
#endif

#endif
