#ifndef MEP_LISP_LSP_DIAGNOSTICS_H
#define MEP_LISP_LSP_DIAGNOSTICS_H

#include "lisp_lsp_call.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LispDocumentDiagnostic {
    LispReaderRange range;
    LispCallSeverity severity;
    Str code, message;
} LispDocumentDiagnostic;

typedef ARRAY(LispDocumentDiagnostic) LispDocumentDiagnostics;

/** @brief Returns owned diagnostics in source order. Release with lisp_lsp_diagnostics_free. */
LispDocumentDiagnostics lisp_lsp_diagnostics(const StrView *lines, size_t count);
/** @brief Returns an owned lint output line without the trailing newline. */
Str lisp_lsp_format_diagnostic(StrView path, LispReaderRange range, LispCallSeverity severity, StrView code, StrView message);
bool lisp_lsp_diagnostic_fails(LispCallSeverity severity);
void lisp_lsp_diagnostics_free(LispDocumentDiagnostics *diagnostics);

#ifdef __cplusplus
}
#endif
#endif
