#ifndef MEP_FISH_TOKENIZER_H
#define MEP_FISH_TOKENIZER_H

#include "fish_parse_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FishTokenType {
    FISH_TOKEN_String,
    FISH_TOKEN_Pipe,
    FISH_TOKEN_Redirect,
    FISH_TOKEN_Background,
    FISH_TOKEN_End,
    FISH_TOKEN_LeftBrace,
    FISH_TOKEN_RightBrace,
    FISH_TOKEN_AndAnd,
    FISH_TOKEN_OrOr,
    FISH_TOKEN_Error,
    FISH_TOKEN_Comment,
} FishTokenType;

typedef enum FishTokenError {
    FISH_TOKERR_None,
    FISH_TOKERR_UnterminatedQuote,
    FISH_TOKERR_UnterminatedSubshell,
    FISH_TOKERR_UnterminatedSlice,
    FISH_TOKERR_UnterminatedEscape,
    FISH_TOKERR_InvalidRedirect,
    FISH_TOKERR_InvalidPipe,
    FISH_TOKERR_ClosingUnopenedSubshell,
    FISH_TOKERR_IllegalSlice,
    FISH_TOKERR_ClosingUnopenedBrace,
    FISH_TOKERR_UnterminatedBrace,
    FISH_TOKERR_ExpectedPcloseFoundBclose,
    FISH_TOKERR_ExpectedBcloseFoundPclose,
} FishTokenError;

enum {
    FISH_TOK_ACCEPT_UNFINISHED = 1, FISH_TOK_SHOW_COMMENTS = 2, FISH_TOK_ARGUMENT_LIST = 4,
    FISH_TOK_CONTINUE_AFTER_ERROR = 8, FISH_TOK_SHOW_BLANK_LINES = 16,
};

typedef struct FishToken {
    FishTokenType type;
    size_t offset, length, error_offset, error_length;
    FishTokenError error;
} FishToken;

typedef struct FishTokenizer {
    const char32_t *text;
    size_t len, cursor, unclosed_braces;
    bool has_next, brace_parser, at_command_position, accept_unfinished;
    bool show_comments, show_blank_lines, continue_after_error, continue_line_after_comment;
} FishTokenizer;

typedef struct FishTokenizerOps {
    void (*quote)(void *ctx, size_t offset);
    void *ctx;
} FishTokenizerOps;

const char *fish_token_error_message(FishTokenError error);
FishTokenizer fish_tokenizer(const char32_t *text, size_t len, unsigned flags);
bool fish_tokenizer_next(FishTokenizer *state, const FishTokenizerOps *ops, FishToken *out);

#ifdef __cplusplus
}
#endif
#endif
