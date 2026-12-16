#ifndef MEP_INDEXED_LSP_SERVER_H
#define MEP_INDEXED_LSP_SERVER_H
#include "indexed_lsp.h"
#include "json.h"

IndexedDiagnostics indexed_collect_diagnostics(IndexedQuery q, StrView source, StrView path, bool lint, bool cli);
int indexed_cli(IndexedWorkspace *ws, int count, char **args);
JsonValue indexed_response(IndexedQuery q, StrView method, StrView uri, StrView path, StrView source,
                           const JsonValue *params, Str *error, int *code);
JsonValue indexed_diagnostics_json(IndexedDiagnostics diagnostics);
#endif
