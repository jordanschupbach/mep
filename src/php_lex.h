#ifndef MEP_PHP_LEX_H
#define MEP_PHP_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PHP_TOK_INLINE_HTML,
    PHP_TOK_OPEN_TAG,
    PHP_TOK_CLOSE_TAG,
    PHP_TOK_VARIABLE,
    PHP_TOK_NAME,
    PHP_TOK_KEYWORD,
    PHP_TOK_NUMBER,
    PHP_TOK_STRING,
    PHP_TOK_HEREDOC,
    PHP_TOK_COMMENT,
    PHP_TOK_DOC_COMMENT,
    PHP_TOK_OPERATOR,
    PHP_TOK_NEWLINE,
} PhpTokenKind;

typedef struct {
    PhpTokenKind kind;
    StrView text;
    size_t offset;
    int line, col, end_line;
} PhpToken;

typedef ARRAY(PhpToken) PhpTokens;

/* Token text borrows the source. code starts in PHP mode for tagless slices. */
PhpTokens php_lex(StrView source, bool code);
void php_tokens_free(PhpTokens *tokens);
bool php_is_keyword(StrView word);

#ifdef __cplusplus
}
#endif
#endif
