#ifndef MEP_OBJC_LSP_CLANG_DIAGNOSTICS_H
#define MEP_OBJC_LSP_CLANG_DIAGNOSTICS_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ObjcSeverity {
    OBJC_ERROR = 1, OBJC_WARNING, OBJC_INFO, OBJC_HINT,
} ObjcSeverity;

typedef struct ObjcClangDiagnostic {
    int line, col, end_col;
    ObjcSeverity severity;
    StrView message;
    bool unnecessary, deprecated;
} ObjcClangDiagnostic;

// Messages borrow from the captured output. Free the array with array_free.
typedef ARRAY(ObjcClangDiagnostic) ObjcClangDiagnostics;
ObjcClangDiagnostics objc_clang_diagnostics(StrView output, const StrView *lines, size_t count);
Str objc_diagnostic_text(StrView path, int line, int col, ObjcSeverity severity, StrView message, StrView code);
bool objc_diagnostic_fails(ObjcSeverity severity);

#ifdef __cplusplus
}
#endif
#endif
