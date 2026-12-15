#ifndef MEP_RUST_LSP_VOCAB_QUERY_H
#define MEP_RUST_LSP_VOCAB_QUERY_H

#include "base/array.h"
#include "rust_lsp_vocab_lookup.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { StrView name; const RustVocabEntry *entry; } RustModuleMember;
typedef struct { const RustVocabEntry *entry; const RustVocabImpl *via; } RustMemberRef;
typedef ARRAY(const RustVocabEntry *) RustEntries;
typedef ARRAY(const RustVocabImpl *) RustImpls;
typedef ARRAY(const RustVocabPreludeName *) RustPrelude;
typedef ARRAY(StrView) RustSupertraits;
typedef ARRAY(RustModuleMember) RustModuleMembers;
typedef ARRAY(RustMemberRef) RustMemberRefs;

/* Returned arrays own their backing storage. Their elements borrow tables. */
Str rust_vocab_canonical_path(StrView path);
const RustVocabEntry *rust_vocab_find(StrView path);
RustEntries rust_vocab_find_all(StrView path);
const RustVocabEntry *rust_vocab_find_member(StrView owner, StrView name);
RustModuleMembers rust_vocab_module_members(StrView module);
RustEntries rust_vocab_own_members(StrView owner);
RustMemberRefs rust_vocab_type_members(StrView type, bool include_blanket);
RustImpls rust_vocab_impls(StrView type);
RustImpls rust_vocab_implementors(StrView trait);
bool rust_vocab_implements(StrView type, StrView trait);
StrView rust_vocab_deref_target(StrView type);
RustSupertraits rust_vocab_supertraits(StrView trait);
RustPrelude rust_vocab_prelude(StrView name, int edition);
const RustVocabEntry *rust_vocab_macro(StrView name);
RustEntries rust_vocab_macros(void);
const char *rust_vocab_kind_name(RustVocabKind kind);

#ifdef __cplusplus
}
#endif
#endif
