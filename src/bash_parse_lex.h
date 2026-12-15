#ifndef MEP_BASH_PARSE_LEX_H
#define MEP_BASH_PARSE_LEX_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

bool bash_lex_is_blank(char c);
bool bash_lex_is_digit(char c);
bool bash_lex_is_meta(char c);
StrView bash_lex_token_text(StrView text, size_t start);
bool bash_lex_is_name_start(char c);
bool bash_lex_is_name_char(char c);
size_t bash_lex_normalize(const char *text, size_t end, size_t pos);

const char *bash_lex_operator(char c, char next, char third);
bool bash_lex_is_reserved(StrView word);
bool bash_lex_is_name(StrView word);
bool bash_lex_is_declaration(StrView word);
bool bash_lex_is_closer(StrView word);
bool bash_lex_is_unary_test(StrView word);
bool bash_lex_is_binary_test(StrView word);
bool bash_lex_looks_like_arith(StrView source, size_t end, size_t pos, size_t opener_len);

/** @brief Scans a plain word at a normalized position, returning SV_NPOS for a nonplain word. */
size_t bash_lex_plain_word_end(StrView text, size_t start, size_t *length);
/** @brief Copies the bytes of a successfully scanned word, omitting line continuations. */
void bash_lex_copy_plain_word(StrView text, size_t start, size_t length, char *out);
bool bash_lex_assignment_ahead(StrView text, size_t start);
bool bash_lex_array_assignment_ahead(StrView source, size_t end, size_t start);
/** @brief Finds a closing backquote after the opener, skipping escaped bytes. */
size_t bash_lex_backquote_end(StrView text, size_t start);

typedef enum BashWordMode {
    BASH_WORD_NORMAL,
    BASH_WORD_DOUBLE_QUOTED,
    BASH_WORD_HEREDOC,
    BASH_WORD_PARAMETER,
    BASH_WORD_REGEX,
    BASH_WORD_EXTGLOB,
    BASH_WORD_SUBSCRIPT,
} BashWordMode;

typedef enum BashWordAction {
    BASH_WORD_STOP,
    BASH_WORD_LITERAL,
    BASH_WORD_SINGLE_QUOTE,
    BASH_WORD_DOUBLE_QUOTE,
    BASH_WORD_DOLLAR,
    BASH_WORD_BACKQUOTE,
    BASH_WORD_PROCESS,
    BASH_WORD_GLOB,
} BashWordAction;

typedef struct BashWordScan {
    BashWordMode mode;
    int depth;
    bool in_double_quotes;
    char extra_stop;
} BashWordScan;

/** @brief Classifies the next word segment. For a literal, advances *pos past its bytes. */
BashWordAction bash_lex_word_action(StrView text, size_t *pos, BashWordScan *scan, bool at_word_start);
bool bash_lex_redirect_ahead(StrView text, size_t start);

typedef struct BashRedirectPrefix {
    size_t fd_end;
    size_t target_start;
    const char *op;
} BashRedirectPrefix;

/** @brief Reads a prefix accepted by bash_lex_redirect_ahead, skipping blanks before its target. */
BashRedirectPrefix bash_lex_redirect_prefix(StrView text, size_t start, Str *fd);

typedef struct BashParameterName {
    size_t start;
    size_t end;
    size_t length;
    bool indirect;
    bool length_prefix;
} BashParameterName;

/** @brief Scans a normalized parameter name after the dollar or opening brace. */
BashParameterName bash_lex_parameter_name(StrView text, size_t start, bool braced);
/** @brief Returns the longest parameter operator or an empty string. */
const char *bash_lex_parameter_operator(StrView text, size_t start);

#ifdef __cplusplus
}
#endif
#endif
