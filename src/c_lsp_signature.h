#ifndef MEP_C_LSP_SIGNATURE_H
#define MEP_C_LSP_SIGNATURE_H

#include "c_ast_fields.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspCallSite {
    StrView name;
    int active_parameter;
} CLspCallSite;

typedef struct CLspStandardSignature {
    StrView label;
    Str documentation;
    StrList parameters;
} CLspStandardSignature;

// The name borrows from lines. A missing call has an empty name.
CLspCallSite c_lsp_call_site(const StrView *lines, size_t line_count, int line, int col);
// On success, the label points to static data and the other fields are owned.
bool c_lsp_standard_signature(StrView name, CLspStandardSignature *out);
void c_lsp_standard_signature_free(CLspStandardSignature *signature);

typedef struct CLspSignatureResult {
    Str label, documentation;
    StrList parameters;
    int active_parameter;
    bool found;
} CLspSignatureResult;

void c_lsp_signature_help(const StrView *lines, size_t count, CPos cursor, CLspSignatureResult *out);
void c_lsp_signature_result_free(CLspSignatureResult *result);

#ifdef __cplusplus
}
#endif
#endif
