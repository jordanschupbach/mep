#ifndef MEP_PYTHON_LSP_EXTERNAL_H
#define MEP_PYTHON_LSP_EXTERNAL_H

#include "python_lsp.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PythonExternalCache PythonExternalCache;

typedef struct {
    PythonExternalCache *cache;
    StrView configured, directory;
} PythonExternalLookup;

PythonExternalCache *python_external_cache_new(void);
void python_external_cache_clear(PythonExternalCache *cache);
void python_external_cache_free(PythonExternalCache *cache);
bool python_external_members(const void *context, StrView name, PythonCompletionOffer offer, void *target);
bool python_external_modules(const void *context, StrView name, PythonCompletionOffer offer, void *target);
PythonType python_external_return_type(const void *context, StrView name);
Str python_external_hover(const PythonExternalLookup *lookup, StrView name);
PythonDefinition python_external_definition(const PythonExternalLookup *lookup, StrView name);

#ifdef __cplusplus
}
#endif
#endif
