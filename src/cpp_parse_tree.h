#ifndef MEP_CPP_PARSE_TREE_H
#define MEP_CPP_PARSE_TREE_H

#include "cpp_parse_decl.h"
#include "cpp_pp_expand.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppAstTreeNode {
    CppNodeFields fields;
    Str name, value, qualified, type_text, type_base, return_suffix, trailing_qualifiers;
    StrList type_args;
    CppParserNodes kids, params, template_params, body, orelse, handlers, bases, decorators;
} CppAstTreeNode;

typedef struct CppParsedTree {
    CppAstTreeNode *unit;
    ARRAY(CppLexError) errors;
    bool truncated;
} CppParsedTree;

// Parses a token stream. The tree and diagnostics own their text.
void cpp_parse_tree(CppParsedTree *out, const CppExprToken *tokens, size_t count, int *brace_depth, size_t line_count);
void cpp_parse_tree_preprocessed(CppParsedTree *out, const CppPpExpandToken *tokens, size_t count, int *brace_depth,
                                 size_t line_count);
void cpp_parse_tree_free(CppParsedTree *tree);

#ifdef __cplusplus
}
#endif
#endif
