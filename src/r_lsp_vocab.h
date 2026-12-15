#ifndef MEP_R_LSP_VOCAB_H
#define MEP_R_LSP_VOCAB_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name, *package, *params, *doc;
} RLspFunctionEntry;

typedef struct {
    const char *name, *detail, *doc;
} RLspVocabEntry;

const RLspFunctionEntry *r_lsp_function_vocab(size_t *count);
const RLspFunctionEntry *r_lsp_find_function(StrView name);
const RLspVocabEntry *r_lsp_keyword_vocab(size_t *count);
const RLspVocabEntry *r_lsp_constant_vocab(size_t *count);
const RLspVocabEntry *r_lsp_operator_vocab(size_t *count);
const RLspVocabEntry *r_lsp_roxygen_vocab(size_t *count);
const RLspVocabEntry *r_lsp_package_vocab(size_t *count);
bool r_lsp_is_base_package(StrView name);
bool r_lsp_is_base_name(StrView name);
const char *const *r_lsp_base_names(size_t *count);

#ifdef __cplusplus
}
#endif
#endif
