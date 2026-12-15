#ifndef MEP_COBOL_LSP_SIGNATURE_H
#define MEP_COBOL_LSP_SIGNATURE_H

#include "cobol_lsp_document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CobolLspSignature {
    bool found;
    Str label;
    StrList params;
    Str documentation;
    int active_param;
} CobolLspSignature;

CobolLspSignature cobol_lsp_signature_at(const CobolLspSourceDocument *doc, int line, int col);
void cobol_lsp_signature_free(CobolLspSignature *signature);

#ifdef __cplusplus
}
#endif
#endif
