#ifndef MEP_CPP_PARSE_STMT_H
#define MEP_CPP_PARSE_STMT_H

#include "cpp_parse_expr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CppStatementChild {
    CPP_STMT_BODY,
    CPP_STMT_ELSE,
    CPP_STMT_HANDLER,
    CPP_STMT_BASE,
} CppStatementChild;

typedef struct CppStmtParser {
    const CppExprParser *expr;
    void (*type_details)(CppNodeFields *node, StrView spelling, StrView base, const StrList *args);
    void (*type_spelling)(CppNodeFields *node, StrView spelling);
    void (*array_type)(CppNodeFields *node);
    void (*set_value)(CppNodeFields *node, StrView value);
    void (*function_details)(CppNodeFields *node, StrView trailing, StrView return_suffix);
    CppNodeFields *(*clone_type)(const CppNodeFields *node);
    void (*decorate)(CppNodeFields *node, const CppNodeFields *attribute);
    // Replaces the corresponding parameter vector and adopts the supplied nodes.
    void (*template_parameters)(CppNodeFields *node, CppNodeFields *const *params, size_t count, bool wrapped);
    void (*discard)(CppNodeFields *node);
    void (*append)(CppNodeFields *parent, CppNodeFields *child, CppStatementChild field);
    void (*tag_details)(CppNodeFields *node, StrView qualified, StrView underlying_type);
    void (*append_declaration)(CppNodeFields *parent, CppNodeFields *child, bool flatten);
} CppStmtParser;

CppNodeFields *cpp_parse_unit(const CppStmtParser *parser);
void cpp_parse_brace_depth(const CppExprParser *parser, int *lines, size_t count);
bool cpp_parse_skip_macro(const CppExprParser *parser);
void cpp_parse_consume_macro(const CppExprParser *parser);
CppNodeFields *cpp_parse_compound(const CppStmtParser *parser);
void cpp_parse_block_into(const CppStmtParser *parser, CppNodeFields *node);
CppNodeFields *cpp_parse_statement(const CppStmtParser *parser);
CppNodeFields *cpp_parse_declaration(const CppStmtParser *parser, bool in_class, StrView access);

CppNodeFields *cpp_parse_static_assert(const CppExprParser *parser);
CppNodeFields *cpp_parse_catch(const CppStmtParser *parser);
CppNodeFields *cpp_parse_module(const CppExprParser *parser, const CppPos *start, StrView form);
typedef void (*CppAttributeSink)(void *context, CppNodeFields *attribute);
bool cpp_parse_attributes(const CppExprParser *parser, void *context, CppAttributeSink sink);

typedef void (*CppDeclarationSink)(void *context, CppNodeFields *declaration, bool flatten);
void cpp_parse_declaration_seq(const CppStmtParser *parser, bool in_class, StrView access, void *context,
                               CppDeclarationSink sink);
CppNodeFields *cpp_parse_namespace(const CppStmtParser *parser, bool is_inline);
CppNodeFields *cpp_parse_using(const CppExprParser *parser);
CppNodeFields *cpp_parse_linkage(const CppStmtParser *parser, bool in_class);
CppNodeFields *cpp_parse_class(const CppStmtParser *parser);
CppNodeFields *cpp_parse_enum(const CppStmtParser *parser);

typedef struct CppSpecifierFlags {
    bool is_typedef, is_static, is_extern, is_inline, is_virtual, is_explicit;
    bool is_constexpr, is_friend, is_mutable, is_const, is_thread_local;
    bool have_type, is_template;
    CppPos start;
} CppSpecifierFlags;

void cpp_parse_specifiers(const CppStmtParser *parser, bool type_only, CppSpecifierFlags *flags, CppNodeFields **type,
                          CppNodeFields **embedded, void *context, CppAttributeSink sink);

#ifdef __cplusplus
}
#endif
#endif
