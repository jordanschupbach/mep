#ifndef MEP_MAXIMA_LSP_DIAGNOSTICS_H
#define MEP_MAXIMA_LSP_DIAGNOSTICS_H

#include "maxima_lsp_walker.h"

#ifdef __cplusplus
extern "C" {
#endif

// Source analysis follows reader syntax and statically visible bindings.
// Dynamic name creation and package loading suppress speculative typo diagnostics.
// Counts and ranges use zero-based lines and byte columns.
//
// Collects sorted diagnostics in a freshly initialized index. An empty
// directory disables load target checks. Free the result with mx_lsp_index_free.
void mx_lsp_diagnose(const MxDocument *doc, StrView directory, MxLspIndex *index);

#ifdef __cplusplus
}
#endif
#endif
