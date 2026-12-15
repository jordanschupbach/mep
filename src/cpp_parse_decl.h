#ifndef MEP_CPP_PARSE_DECL_H
#define MEP_CPP_PARSE_DECL_H

#include "cpp_parse_stmt.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppDeclaratorFields {
    int ptr_depth;
    bool is_ref, is_function, is_array, is_pack, is_override;
    bool is_const_method, is_noexcept, has_initializer, valid;
    CppPos start, end;
    size_t type_suffix_start, type_suffix_end;
} CppDeclaratorFields;

typedef ARRAY(CppNodeFields *) CppParserNodes;

typedef struct CppDeclarator {
    CppDeclaratorFields fields;
    CppParsedName name;
    Str trailing;
    CppParserNodes params, bindings;
    CppNodeFields *trailing_return, *initializer;
} CppDeclarator;

void cpp_parse_declarator(const CppStmtParser *parser, CppDeclarator *out, bool abstract_ok, bool allow_suffix);
void cpp_parse_parameters(const CppStmtParser *parser, CppParserNodes *out);
CppNodeFields *cpp_parse_type_id(const CppStmtParser *parser, bool allocation);
CppNodeFields *cpp_parse_lambda(const CppStmtParser *parser);
CppNodeFields *cpp_parse_simple_declaration(const CppStmtParser *parser, bool in_class, StrView access,
                                            CppNodeFields *const *attributes, size_t count);
CppNodeFields *cpp_parse_binding_declaration(const CppStmtParser *parser, bool catch_parameter);
void cpp_declarator_free(const CppStmtParser *parser, CppDeclarator *decl);

#ifdef __cplusplus
}
#endif
#endif
