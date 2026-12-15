#ifndef MEP_GAP_LSP_NAMES_H
#define MEP_GAP_LSP_NAMES_H

#include "base/str.h"
#include "gap_lsp_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapBinder {
    const char *callee;
    bool has_set;
    const char *suffix;
    int symbol_kind;
} GapBinder;

const GapVocabEntry *gap_lsp_vocab_lower_bound(StrView name);
const char *const *gap_lsp_global_lower_bound(StrView name);
bool gap_lsp_known_global(StrView name);
bool gap_lsp_documented(StrView name);
int gap_lsp_completion_kind(const char *kind);
const char *gap_lsp_kind_word(const char *kind);
const GapBinder *gap_lsp_find_binder(StrView callee);
void gap_lsp_bound_names(const GapBinder *binder, StrView name, StrList *out);
bool gap_lsp_installer(StrView callee);
bool gap_lsp_ident_char(int c);
bool gap_lsp_valid_identifier(StrView name);
StrList gap_lsp_top_level_names(StrView text);

#ifdef __cplusplus
}
#endif
#endif
