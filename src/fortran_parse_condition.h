#ifndef MEP_FORTRAN_PARSE_CONDITION_H
#define MEP_FORTRAN_PARSE_CONDITION_H

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranMacroValue {
    bool defined, predefined;
    StrView body;
} FortranMacroValue;

typedef FortranMacroValue (*FortranMacroLookup)(const void *context, StrView name);

bool fortran_parse_condition(StrView expression, FortranMacroLookup lookup,
                             const void *context, bool *certain);

typedef struct FortranConditionFrame {
    bool parent_active, active, taken, certain;
} FortranConditionFrame;

typedef ARRAY(FortranConditionFrame) FortranConditions;

bool fortran_conditions_active(const FortranConditions *conditions);
bool fortran_conditions_certain(const FortranConditions *conditions);

// Returns true for conditional directives. On mismatch, sets an error message.
bool fortran_conditions_directive(FortranConditions *conditions, StrView name, StrView argument,
                                  FortranMacroLookup lookup, const void *context, const char **error);

typedef struct FortranMacro {
    Str body;
    StrList parameters;
    bool function_like, defined, predefined;
} FortranMacro;

typedef struct FortranMacros {
    StrMap entries;
    size_t defined_count, predefined_count;
} FortranMacros;

void fortran_macros_init(FortranMacros *macros);
void fortran_macros_add_gfortran_predefines(FortranMacros *macros);
void fortran_macros_free(FortranMacros *macros);
void fortran_macros_seal_predefined(FortranMacros *macros);
void fortran_macro_define(FortranMacros *macros, StrView name, StrView body);
void fortran_macro_define_directive(FortranMacros *macros, StrView argument);
void fortran_macro_undefine(FortranMacros *macros, StrView argument);
const FortranMacro *fortran_macro_find(const FortranMacros *macros, StrView name);
FortranMacroValue fortran_macro_lookup(const void *macros, StrView name);
Str fortran_macro_substitute(const FortranMacro *macro, const StrList *arguments);

typedef struct FortranMacroToken {
    StrView text;
    int line;
    bool name;
} FortranMacroToken;

typedef struct FortranExpansionOps {
    FortranMacroToken (*token)(const void *context, size_t index);
    void (*copy)(void *context, size_t index);
    void (*expand)(void *context, size_t index, StrView body, int depth);
} FortranExpansionOps;

// Returns false when the input can be retained unchanged.
bool fortran_macros_expand(const FortranMacros *macros, size_t count, int depth,
                           const FortranExpansionOps *ops, void *context);

// The name borrows from text. The caller owns the comment-free argument.
StrView fortran_directive_parts(StrView text, Str *argument);

typedef struct FortranPreprocessor {
    FortranMacros macros;
    FortranConditions conditions;
} FortranPreprocessor;

typedef struct FortranPreprocessorOps {
    void (*directive)(void *ctx, int line, StrView name, StrView text, bool active);
    void (*include)(void *ctx);
    void (*error)(void *ctx, int line, int end_line, StrView message);
} FortranPreprocessorOps;

void fortran_preprocessor_init(FortranPreprocessor *state);
void fortran_preprocessor_free(FortranPreprocessor *state);
bool fortran_preprocessor_active(const FortranPreprocessor *state);
void fortran_preprocessor_directive(FortranPreprocessor *state, StrView text, int line, int end_line,
                                    const FortranPreprocessorOps *ops, void *ctx);
void fortran_preprocessor_finish(const FortranPreprocessor *state, int lines,
                                 const FortranPreprocessorOps *ops, void *ctx);
void fortran_preprocessor_user_macros(const FortranPreprocessor *state,
                                      void (*emit)(void *ctx, StrView name, StrView body), void *ctx);

#ifdef __cplusplus
}
#endif

#endif
