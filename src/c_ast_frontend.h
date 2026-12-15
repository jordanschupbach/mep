#ifndef MEP_C_AST_FRONTEND_H
#define MEP_C_AST_FRONTEND_H

#include "base/array.h"
#include "c_ast_preprocessor.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CAstFrontendToken {
    CAstLexToken token;
    bool active;
} CAstFrontendToken;

typedef struct CAstFrontendDirective {
    CAstLexSpan span;
    CAstDirective parsed;
    bool active, taken;
    int group_start, matching_end;
} CAstFrontendDirective;

typedef struct CAstFrontendComment {
    CAstLexSpan span;
    StrView text;
    bool block, own_line;
} CAstFrontendComment;

typedef struct CAstFrontendError {
    CAstLexSpan span;
    const char *code;
    Str message;
} CAstFrontendError;

typedef struct CAstFrontend {
    CAstSource source;
    ARRAY(CAstFrontendToken) tokens;
    ARRAY(CAstFrontendDirective) directives;
    ARRAY(CAstFrontendComment) comments;
    ARRAY(CAstFrontendError) errors;
    ARRAY(int) bracket_depth;
} CAstFrontend;

// Initializes out with owned source and diagnostics. Token, comment and
// directive views remain valid until c_ast_frontend_free.
void c_ast_frontend_read(CAstFrontend *out, const StrView *lines, size_t line_count);
void c_ast_frontend_free(CAstFrontend *out);

#ifdef __cplusplus
}
#endif
#endif
