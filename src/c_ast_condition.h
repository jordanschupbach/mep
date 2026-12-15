#ifndef MEP_C_AST_CONDITION_H
#define MEP_C_AST_CONDITION_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CAstTruth { C_AST_FALSE, C_AST_TRUE, C_AST_UNKNOWN } CAstTruth;

typedef struct CAstMacroValue {
    bool defined, function_like;
    StrView body;
} CAstMacroValue;

// Return false when the file has no event for the name. Macro bodies are
// borrowed for the duration of the top-level evaluation.
typedef bool (*CAstMacroLookup)(void *context, StrView name, CAstMacroValue *value);
CAstTruth c_ast_condition(StrView expression, CAstMacroLookup lookup, void *context);

#ifdef __cplusplus
}
#endif
#endif
