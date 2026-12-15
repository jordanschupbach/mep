#ifndef MEP_CRYSTAL_LSP_DIAGNOSTICS_H
#define MEP_CRYSTAL_LSP_DIAGNOSTICS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int start_line, start_col, end_line, end_col; } CrystalDiagRange;
typedef enum {
    CRYSTAL_DIAG_ERROR = 1,
    CRYSTAL_DIAG_WARNING,
    CRYSTAL_DIAG_INFO,
    CRYSTAL_DIAG_HINT
} CrystalDiagSeverity;
typedef struct {
    CrystalDiagRange range;
    CrystalDiagSeverity severity;
    StrView code, message;
    bool unnecessary;
} CrystalDiagnostic;
typedef struct { CrystalDiagRange range; StrView text; } CrystalDiagSite;
typedef struct { int parent; bool has_macro, closure; } CrystalDiagScope;
typedef struct {
    CrystalDiagSite site;
    int scope, reads, bind_kind;
    bool parameter, block_parameter, abstract_owner;
} CrystalDiagLocal;
typedef struct {
    size_t line_count, warning_count, scope_count, local_count, shadow_count, unreachable_count, require_count;
    bool parsed;
    int error_line, error_col;
    StrView error;
} CrystalDiagInput;
typedef struct {
    StrView (*line)(void* context, size_t index);
    CrystalDiagSite (*warning)(void* context, size_t index);
    CrystalDiagScope (*scope)(void* context, size_t index);
    CrystalDiagLocal (*local)(void* context, size_t index);
    CrystalDiagSite (*shadow)(void* context, size_t index);
    CrystalDiagRange (*unreachable)(void* context, size_t index);
    CrystalDiagSite (*require_site)(void* context, size_t index);
    bool (*exists)(const char* path);
    bool (*directory)(const char* path);
    void (*emit)(void* context, CrystalDiagnostic diagnostic);
} CrystalDiagOps;

typedef void (*CrystalDiagnosticEmit)(void* context, CrystalDiagnostic diagnostic);
void crystal_lsp_document_diagnostics(const StrList* lines, StrView path, CrystalDiagnosticEmit emit, void* context);
void crystal_lsp_diagnostics(CrystalDiagInput input, StrView path, const CrystalDiagOps* ops, void* context);
void crystal_lsp_format_diagnostic(Str* out, StrView path, CrystalDiagnostic diagnostic);
bool crystal_lsp_diagnostic_fails(CrystalDiagSeverity severity);

#ifdef __cplusplus
}
#endif

#endif
