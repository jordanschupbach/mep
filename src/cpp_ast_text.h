#ifndef MEP_CPP_AST_TEXT_H
#define MEP_CPP_AST_TEXT_H

#include "base/str.h"
#include "cpp_ast_fields.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppAstTypeView {
    StrView spelling, base;
    int ptr_depth;
    bool is_ref;
} CppAstTypeView;

typedef struct CppAstParamView {
    StrView name;
    CppAstTypeView type;
    bool has_default;
    bool ellipsis;
} CppAstParamView;

Str cpp_ast_qualified_name(StrView prefix, StrView name);
Str cpp_ast_type_text(CppAstTypeView type);
Str cpp_ast_signature_text(StrView name, const CppAstParamView *params, size_t count, StrView qualifiers);

StrView cpp_ast_type_base(StrView base, StrView spelling);
bool cpp_ast_fundamental_spelling(StrView text);

typedef StrView (*CppAstReadLine)(const void *lines, size_t i);
Str cpp_ast_spell_source(const void *lines, size_t count, CppAstReadLine read, CppPos from, CppPos to);

typedef struct CppAstParameterSpelling {
    StrView name;
    CppAstTypeView type;
    CppPos initializer_start, initializer_end;
    bool present, variadic, ellipsis, has_default, has_initializer;
} CppAstParameterSpelling;

typedef CppAstParameterSpelling (*CppAstReadParameter)(const void *params, size_t i);
Str cpp_ast_return_type_text(CppAstTypeView type, StrView declarator_suffix);
Str cpp_ast_parameter_list_text(const void *params, size_t count, CppAstReadParameter read,
                                 const void *lines, size_t line_count, CppAstReadLine read_line);

typedef struct CppAstExprView {
    CppNodeKind kind;
    StrView name, value;
    size_t child_count;
    CppPos start, name_pos;
} CppAstExprView;

typedef struct CppAstExprAccess {
    CppAstExprView (*read)(const void *node);
    const void *(*child)(const void *node, size_t i);
    const void *(*else_branch)(const void *node);
} CppAstExprAccess;

// Returns an empty string for expressions that cannot be compared by spelling.
Str cpp_ast_render_expression(const void *node, CppAstExprAccess access);
bool cpp_ast_has_side_effect(const void *node, CppAstExprAccess access);

#ifdef __cplusplus
}
#endif
#endif
