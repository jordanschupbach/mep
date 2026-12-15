#ifndef MEP_FISH_PARSE_LEX_H
#define MEP_FISH_PARSE_LEX_H

#include "fish_parse_validation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FishCmdsub {
    size_t start, end, num_closing;
} FishCmdsub;

size_t fish_comment_end(const char32_t *text, size_t len, size_t pos);
size_t fish_quote_end(const char32_t *text, size_t len, size_t pos, char32_t quote);
bool fish_token_string_char(char32_t c, char32_t next);
bool fish_token_delimiter(char32_t c, char32_t next);
int fish_locate_cmdsub(const char32_t *text, size_t len, size_t *cursor, bool allow_incomplete,
                      bool *is_quoted, bool *has_dollar, FishCmdsub *out);

typedef struct FishPipeOrRedir {
    long fd;
    bool is_pipe;
    size_t consumed;
} FishPipeOrRedir;

bool fish_pipe_or_redir(const char32_t *text, size_t len, FishPipeOrRedir *out);
size_t fish_assignment_equals(const char32_t *text, size_t len, FishNameChar valid);
bool fish_keyword_char(char32_t c);
void fish_decode_utf8(StrView text, void (*emit)(void *ctx, char32_t codepoint, size_t byte), void *ctx);

#ifdef __cplusplus
}
#endif
#endif
