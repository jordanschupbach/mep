#ifndef MEP_PYTHON_LSP_COMPLETION_H
#define MEP_PYTHON_LSP_COMPLETION_H

#include "python_ast_native.h"
#include "python_lsp_types.h"
#include "python_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    StrView prefix, import_package, from_module;
    const PyNode *receiver;
    int replace_start, replace_end, scope;
    bool after_dot, import_module, import_alias, from_import;
    bool after_raise, def_in_class, decorator;
} PythonCompletionContext;

// Text fields borrow the source line. The receiver borrows the parsed tree.
PythonCompletionContext python_lsp_completion_context(PythonLspSource source, const PyNode *module,
                                                       const PythonScopes *scopes, PythonPosition pos);

typedef struct {
    Str label, insert_text, detail, documentation;
    int kind, replace_start, replace_end;
} PythonCompletion;

typedef ARRAY(PythonCompletion) PythonCompletions;
typedef void (*PythonCompletionOffer)(void *context, StrView name, int kind, StrView detail, StrView doc);
typedef bool (*PythonExternalCompletion)(const void *context, StrView name, PythonCompletionOffer offer,
                                         void *offer_context);

typedef struct {
    StrView doc_dir, file_name;
    bool check_files;
    PythonExternalCompletion members, modules;
    PythonExternalReturnType return_type;
    const void *context;
} PythonCompletionOptions;

PythonCompletions python_lsp_completions(PythonLspSource source, const PythonParseResult *parse,
                                         const PythonLspAnalysis *analysis, PythonPosition pos,
                                         const PythonCompletionOptions *options);
void python_lsp_completions_free(PythonCompletions *items);

#ifdef __cplusplus
}
#endif
#endif
