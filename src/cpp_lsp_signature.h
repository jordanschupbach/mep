#ifndef MEP_CPP_LSP_SIGNATURE_H
#define MEP_CPP_LSP_SIGNATURE_H

#include "cpp_lsp_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppIndexSignature {
    bool found;
    Str label, documentation;
    StrList params, param_docs;
    int active_param;
} CppIndexSignature;

CppIndexSignature cpp_index_signature_at(const CppIndexData *index, const StrView *lines, size_t count,
                                          int line, int col);
void cpp_index_free_signature(CppIndexSignature *signature);

#ifdef __cplusplus
}
#endif

#endif
