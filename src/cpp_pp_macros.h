#ifndef MEP_CPP_PP_MACROS_H
#define MEP_CPP_PP_MACROS_H

#include "base/map.h"
#include "cpp_pp_expand.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppPpMacro {
    CppPpMacroView view;
    CppLexPos pos;
    int line;
    bool predefined;
} CppPpMacro;

typedef struct CppPpMacros {
    StrMap entries;
} CppPpMacros;

void cpp_pp_macros_init(CppPpMacros *macros);
void cpp_pp_macros_free(CppPpMacros *macros);
void cpp_pp_macros_reset(CppPpMacros *macros, const StrView *defines, size_t count);
bool cpp_pp_macro_lookup(void *context, StrView name, Arena *scratch, CppPpMacroView *out);
bool cpp_pp_macro_defined(void *context, StrView name);
// Copies the input. Returns the old zero-based line when a source definition changes, or -1.
int cpp_pp_macro_define(CppPpMacros *macros, CppPpMacro macro);
void cpp_pp_macro_undef(CppPpMacros *macros, StrView name);

typedef struct CppPpMacroEvent {
    size_t token_index;
    size_t directive_index;
} CppPpMacroEvent;

typedef void (*CppPpApplyEvent)(void *context, size_t directive_index);
typedef void (*CppPpEmitTokens)(void *context, const CppPpExpandToken *tokens, size_t count);
// Emitted token views are borrowed for the duration of the callback.
void cpp_pp_replay(CppPpExpansion *expansion, const CppPpExpandTokens *kept,
                   const CppPpMacroEvent *events, size_t event_count, void *context,
                   CppPpApplyEvent apply, CppPpEmitTokens emit);

#ifdef __cplusplus
}
#endif
#endif
