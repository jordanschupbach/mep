#ifndef MEP_CPP_LSP_VOCAB_H
#define MEP_CPP_LSP_VOCAB_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// One entry of the server's built-in C++ vocabulary: a keyword, a
// standard-library name, a header or a member, with the short annotation
// a completion list shows (`detail`, a signature where there is one) and
// the sentence hover shows (`doc`).
typedef struct CppLspVocabEntry {
    const char *name, *detail, *doc;
} CppLspVocabEntry;

typedef struct CppLspVocab {
    const CppLspVocabEntry *items;
    size_t count;
} CppLspVocab;

typedef struct CppLspMemberTable {
    const char *type;
    CppLspVocab members;
} CppLspMemberTable;

CppLspVocab cpp_lsp_keyword_vocab(void);
CppLspVocab cpp_lsp_directive_vocab(void);
CppLspVocab cpp_lsp_header_vocab(void);
CppLspVocab cpp_lsp_std_vocab(void);
const CppLspMemberTable *cpp_lsp_member_tables(size_t *count);
const CppLspMemberTable *cpp_lsp_type_members(StrView type);
const CppLspVocabEntry *cpp_lsp_vocab_find(CppLspVocab vocab, StrView name);
// Set cursor to zero before the first search. Matches are returned in table order.
const CppLspVocabEntry *cpp_lsp_vocab_next_prefix(CppLspVocab vocab, StrView prefix, size_t *cursor);
bool cpp_lsp_is_known_name(StrView name);
StrView cpp_lsp_header_for_name(StrView name);

#ifdef __cplusplus
}
#endif
#endif
