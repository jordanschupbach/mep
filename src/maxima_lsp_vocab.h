#ifndef MEP_MAXIMA_LSP_VOCAB_H
#define MEP_MAXIMA_LSP_VOCAB_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "maxima_lsp_builtin_names.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MaximaLspVocabEntry {
    const char *name;
    const char *detail;
    const char *doc;
} MaximaLspVocabEntry;

extern const MaximaLspVocabEntry kMaximaLspKeywords[];
extern const size_t kMaximaLspKeywordsCount;
extern const MaximaLspVocabEntry kMaximaLspOperators[];
extern const size_t kMaximaLspOperatorsCount;
extern const MaximaLspVocabEntry kMaximaLspConstants[];
extern const size_t kMaximaLspConstantsCount;
extern const MaximaLspVocabEntry kMaximaLspFunctions[];
extern const size_t kMaximaLspFunctionsCount;

// Look up an exact byte spelling across all four prose tables.
const MaximaLspVocabEntry *maxima_lsp_find_vocab(const char *name, size_t length);
const MaximaBuiltinDecl *maxima_lsp_find_builtin(const char *name, size_t length);
// Finds the first documented name at the smallest distance of at most one edit.
const char *maxima_lsp_suggest_builtin(const char *name, size_t length);
bool maxima_lsp_is_protected_name(const char *name, size_t length);

// Iterates over overloads separated by " | ".
bool maxima_lsp_next_signature(StrView *rest, StrView *signature);

// Returns the parameter body, then iterates over top-level comma-separated parameters.
StrView maxima_lsp_signature_body(StrView signature);
bool maxima_lsp_next_parameter(StrView *rest, StrView *parameter);

#ifdef __cplusplus
}
#endif

#endif
