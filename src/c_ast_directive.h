#ifndef MEP_C_AST_DIRECTIVE_H
#define MEP_C_AST_DIRECTIVE_H

#include "c_ast_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CAstDirectiveKind {
    C_AST_PP_NONE, C_AST_PP_INCLUDE, C_AST_PP_DEFINE, C_AST_PP_UNDEF, C_AST_PP_IF, C_AST_PP_IFDEF,
    C_AST_PP_IFNDEF, C_AST_PP_ELIF, C_AST_PP_ELIFDEF, C_AST_PP_ELSE, C_AST_PP_ENDIF, C_AST_PP_LINE,
    C_AST_PP_ERROR, C_AST_PP_WARNING, C_AST_PP_PRAGMA, C_AST_PP_EMBED, C_AST_PP_UNKNOWN,
} CAstDirectiveKind;

typedef struct CAstDirective {
    CAstDirectiveKind kind;
    StrView keyword, name, text, header, body;
    int name_col, name_end_col, header_col, header_end_col;
    bool angled, function_like, variadic;
    StrList params;
    Str rewritten_text;
} CAstDirective;

// The input starts at the opening hash. The result borrows the input
// and owns its parameter strings and any rewritten condition.
CAstDirective c_ast_directive_parse(StrView line, int base_col);
void c_ast_directive_free(CAstDirective *directive);

#ifdef __cplusplus
}
#endif
#endif
