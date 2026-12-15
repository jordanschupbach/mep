#ifndef MEP_CPP_PP_EXPAND_H
#define MEP_CPP_PP_EXPAND_H

#include "base/mem.h"
#include "cpp_ast_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppPpExpandToken {
    CppLexToken lex;
    bool from_macro;
} CppPpExpandToken;
typedef ARRAY(CppPpExpandToken) CppPpExpandTokens;

typedef struct CppPpMacroView {
    StrView name;
    const StrView *params;
    size_t param_count;
    const CppPpExpandToken *body;
    size_t body_count;
    bool function_like, variadic;
} CppPpMacroView;

// A lookup may allocate a view in the scratch arena. Borrowed inputs must stay
// live until the expansion finishes and its output has been consumed.
typedef bool (*CppPpMacroLookup)(void *context, StrView name, Arena *scratch, CppPpMacroView *macro);

typedef struct CppPpExpansion {
    size_t budget;
    bool truncated;
    int call_depth;
    CppPpMacroLookup lookup;
    void *context;
    Arena scratch;
} CppPpExpansion;

CppPpExpansion cpp_pp_expansion_init(CppPpMacroLookup lookup, void *context);
void cpp_pp_expand_all(CppPpExpansion *state, const CppPpExpandTokens *in, CppPpExpandTokens *out);
size_t cpp_pp_try_expand(CppPpExpansion *state, const CppPpExpandTokens *in, size_t start, CppPpExpandTokens *out);
/** @brief Frees temporary spellings and macro views, retaining the budget and truncation state. */
void cpp_pp_expansion_clear(CppPpExpansion *state);

#ifdef __cplusplus
}
#endif
#endif
