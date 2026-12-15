#ifndef MEP_CSHARP_TREE_DIAGNOSTICS_H
#define MEP_CSHARP_TREE_DIAGNOSTICS_H

#include "csharp_syntax.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t code;
    uint8_t severity;
    int start;
    int end;
    Str message;
} CsTreeDiagnostic;

/* Append CsTreeDiagnostic elements to a zero-initialized builder. Free it even if collection fails. */
bool cs_tree_collect_diagnostics(const CsGreenNode* root, CsSyntaxBuilder* output);

void cs_tree_free_diagnostics(CsSyntaxBuilder* output);
void cs_tree_format_diagnostic(const CsGreenDiagnostic* record, Str* message);

#ifdef __cplusplus
}
#endif

#endif
