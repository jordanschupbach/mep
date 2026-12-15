#ifndef MEP_C_AST_PREPROCESSOR_H
#define MEP_C_AST_PREPROCESSOR_H

#include "c_ast_directive.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CAstPpToken {
    int line;
    int directive;
    int bracket_delta;
    bool active;
} CAstPpToken;

typedef struct CAstPpDirective {
    CAstDirectiveKind kind;
    CPos start;
    StrView keyword, name, text, body;
    bool function_like, active, taken;
    int group_start, matching_end;
} CAstPpDirective;

typedef void (*CAstPpError)(void *context, CAstLexSpan span, const char *code, StrView message);

int c_ast_bracket_delta(CAstTokenKind kind, StrView text);
void c_ast_bracket_depth(const CAstPpToken *tokens, size_t token_count, int *depth, size_t line_count);

void c_ast_check_directive(const CAstPpDirective *directive, StrView header, CAstPpError error, void *context);

// Updates token activity and directive group links in source order.
void c_ast_select_arms(CAstPpToken *tokens, size_t token_count, CAstPpDirective *directives,
                       size_t directive_count, CAstPpError error, void *context);

#ifdef __cplusplus
}
#endif
#endif
