#ifndef MEP_PYTHON_LSP_TYPES_H
#define MEP_PYTHON_LSP_TYPES_H

#include "python_ast_native.h"
#include "python_lsp_analysis.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PythonType PythonType;
typedef ARRAY(PythonType) PythonTypes;

struct PythonType {
    Str qualified_name;
    PythonTypes elements;
};

typedef PythonType (*PythonExternalReturnType)(const void *context, StrView qualified);

Str python_lsp_receiver_type(const PythonLspAnalysis *analysis, const PyNode *expr, int scope);
Str python_lsp_qualified_name(const PythonLspAnalysis *analysis, const PyNode *module, const PyNode *expr,
                              int scope, PythonExternalReturnType external_return, const void *context);
Str python_lsp_qualified_name_at(const PythonLspAnalysis *analysis, const PythonParseResult *parse,
                                 PythonPosition pos, PythonExternalReturnType external_return, const void *context);
void python_type_free(PythonType *type);
PythonType *python_type_append_element(PythonType *type);

#ifdef __cplusplus
}
#endif
#endif
