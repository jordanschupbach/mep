// The keyword / attribute tables and the prelude lookup by name over the
// generated std vocabulary: see rust_lsp_vocab.h.
#include "rust_lsp_vocab.h"

static RustEntries all_entries(const RustVocabEntry *entries, size_t count) {
    RustEntries result = ARRAY_INIT;
    if (count) array_reserve(&result, count);
    for (size_t i = 0; i < count; ++i) array_push(&result, &entries[i]);
    return result;
}

RustPrelude rust_vocab_prelude_find(StrView name, int edition) {
    if (name.len == 0) return (RustPrelude)ARRAY_INIT;
    return rust_vocab_prelude(name, edition);
}

RustPrelude rust_vocab_prelude_all(int edition) { return rust_vocab_prelude((StrView){0}, edition); }

const RustVocabEntry *rust_vocab_keyword(StrView name) {
    return rust_vocab_named_entry(kRustVocabKeywords, kRustVocabKeywordCount, name);
}

RustEntries rust_vocab_keywords(void) { return all_entries(kRustVocabKeywords, kRustVocabKeywordCount); }

const RustVocabEntry *rust_vocab_attribute(StrView name) {
    return rust_vocab_named_entry(kRustVocabAttributes, kRustVocabAttributeCount, name);
}

RustEntries rust_vocab_attributes(void) { return all_entries(kRustVocabAttributes, kRustVocabAttributeCount); }

size_t rust_vocab_size(void) { return kRustVocabCount; }

const RustVocabEntry *rust_vocab_at(size_t i) { return &kRustVocab[i]; }
