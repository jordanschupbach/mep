#ifndef MEP_BASH_LSP_VOCAB_H
#define MEP_BASH_LSP_VOCAB_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BashLspVocabEntry {
    const char *name;
    const char *synopsis;
    const char *doc;
} BashLspVocabEntry;

typedef struct BashLspOption {
    const char *builtin, *option, *arg, *doc;
} BashLspOption;

typedef struct BashLspVocabulary {
    const BashLspVocabEntry *items;
    size_t count;
} BashLspVocabulary;

typedef struct BashLspOptionsTable {
    const BashLspOption *items;
    size_t count;
} BashLspOptionsTable;

BashLspVocabulary bash_lsp_builtin_vocab(void);
BashLspVocabulary bash_lsp_keyword_vocab(void);
BashLspVocabulary bash_lsp_variable_vocab(void);
BashLspVocabulary bash_lsp_test_operator_vocab(void);
BashLspVocabulary bash_lsp_expansion_vocab(void);
BashLspVocabulary bash_lsp_set_option_vocab(void);
BashLspVocabulary bash_lsp_shopt_vocab(void);
BashLspOptionsTable bash_lsp_builtin_options(void);
const BashLspVocabEntry *bash_lsp_vocab_find(BashLspVocabulary vocab, StrView name);

#ifdef __cplusplus
}
#endif
#endif
