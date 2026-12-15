#ifndef MEP_RUBY_LSP_DIAGNOSTIC_H
#define MEP_RUBY_LSP_DIAGNOSTIC_H

#include "ruby_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { int line, col, end_line, end_col; } RubySourceRange;
typedef struct { StrView name; RubySourceRange range; bool relative, conditional; } RubyRequireView;
typedef struct {
    RubySourceRange range;
    const char *code;
    Str message;
    int severity;
} RubySourceDiagnostic;
typedef ARRAY(RubySourceDiagnostic) RubySourceDiagnostics;

RubySourceDiagnostics ruby_lsp_diagnose(TSNode root, StrView source, const StrView *lines, size_t count,
                                       StrView path, const RubyRequireView *requirements, size_t require_count);
void ruby_lsp_diagnostics_free(RubySourceDiagnostics *diagnostics);
Str ruby_lsp_diagnostic_label(StrView path, RubySourceRange range, int severity, StrView message, StrView code);

#ifdef __cplusplus
}
#endif
#endif
