#ifndef MEP_FORTRAN_LSP_SERVER_BRIDGE_H
#define MEP_FORTRAN_LSP_SERVER_BRIDGE_H

#include "base/str.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

int fortran_lsp_run_stdio(void);
bool fortran_lsp_lint_text(StrView text, StrView filename);
Str fortran_lsp_check_text(StrView text, StrView filename);

typedef enum FortranLspRequest {
    FORTRAN_LSP_COMPLETION, FORTRAN_LSP_HOVER, FORTRAN_LSP_SYMBOLS, FORTRAN_LSP_FOLDS,
    FORTRAN_LSP_DEFINITION, FORTRAN_LSP_REFERENCES, FORTRAN_LSP_HIGHLIGHTS, FORTRAN_LSP_SIGNATURE,
    FORTRAN_LSP_PREPARE_RENAME, FORTRAN_LSP_RENAME, FORTRAN_LSP_FORMAT
} FortranLspRequest;

typedef struct FortranLspRequestParams {
    StrView uri, new_name;
    int line, column;
    bool include_declaration;
} FortranLspRequestParams;

typedef struct FortranLspWireOps {
    void (*root)(void *context, StrView uri);
    void (*save)(void *context, StrView uri);
    void *(*analyze)(void *context, StrView path, const StrList *lines);
    bool (*stale)(void *context, const void *analysis);
    void (*release)(void *analysis);
    void (*close)(void *context, StrView path);
    JsonValue (*diagnostics)(const void *analysis);
    JsonValue (*request)(FortranLspRequest kind, const FortranLspRequestParams *params, const void *analysis, Str *error);
} FortranLspWireOps;

int fortran_lsp_wire_run(const FortranLspWireOps *ops, void *context);
Str fortran_lsp_path_of_uri(StrView uri);
Str fortran_lsp_uri_of_path(StrView path);
#ifdef __cplusplus
}
#endif

#endif
