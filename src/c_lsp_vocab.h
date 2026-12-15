#ifndef MEP_C_LSP_VOCAB_H
#define MEP_C_LSP_VOCAB_H

#include "base/str.h"
#include "c_lsp_std_names.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CLspVocabEntry {
    const char *name, *detail, *doc;
} CLspVocabEntry;

typedef struct CLspVocab {
    const CLspVocabEntry *items;
    size_t count;
} CLspVocab;

CLspVocab c_lsp_keyword_vocab(void);
CLspVocab c_lsp_directive_vocab(void);
bool c_lsp_is_standard_name(StrView name);
bool c_lsp_knows_header(StrView header);
size_t c_lsp_header_member_count(StrView header);
CLspVocabEntry c_lsp_decl_vocab(const CStdDecl *decl);
bool c_lsp_lookup_standard_name(StrView name, CLspVocabEntry *out);
StrView c_lsp_header_of(StrView name);

#ifdef __cplusplus
}
#endif

#endif
