#ifndef MEP_RUST_LSP_VOCAB_LOOKUP_H
#define MEP_RUST_LSP_VOCAB_LOOKUP_H

#include "base/str.h"
#include "rust_lsp_vocab_data.h"

#ifdef __cplusplus
extern "C" {
#endif

const RustVocabEntry *rust_vocab_lower_bound(StrView path, StrView name);
const RustVocabAlias *rust_vocab_find_alias(StrView alias);
bool rust_vocab_resolve(StrView path, Str *owner, Str *member);
const RustVocabEntry *rust_vocab_named_entry(const RustVocabEntry *table, size_t count, StrView name);

#ifdef __cplusplus
}
#endif
#endif
