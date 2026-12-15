#ifndef MEP_LISP_LSP_VOCAB_H
#define MEP_LISP_LSP_VOCAB_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// Prose for commonly used names. The complete exported symbol list is
// generated separately in lisp_lsp_cl_names.c.
typedef struct LispLspVocabEntry {
    const char *name;    // Canonical uppercase name.
    const char *detail;  // Usage shape or short category.
    const char *doc;
} LispLspVocabEntry;

typedef enum LispLspVocabKind {
    LISP_LSP_VOCAB_SPECIAL_FORMS,
    LISP_LSP_VOCAB_MACROS,
    LISP_LSP_VOCAB_FUNCTIONS,
    LISP_LSP_VOCAB_LAMBDA_KEYWORDS,
    LISP_LSP_VOCAB_DECLARATIONS,
    LISP_LSP_VOCAB_LOOP_KEYWORDS,
} LispLspVocabKind;

typedef struct LispLspVocab {
    const LispLspVocabEntry *entries;
    size_t count;
} LispLspVocab;

/** @brief Borrows an immutable table in its original declaration order. */
LispLspVocab lisp_lsp_vocab(LispLspVocabKind kind);
/** @brief Finds a canonical name across the prose tables other than LOOP. */
const LispLspVocabEntry *lisp_lsp_find_vocab(StrView upper_name);
const LispLspVocabEntry *lisp_lsp_find_loop_keyword(StrView upper_name);

#ifdef __cplusplus
}

// --- C++ shim
#include "base/cxx_shim.h"

namespace lisp_vocab_shim {
template <LispLspVocabKind Kind>
inline const std::vector<LispLspVocabEntry> &table() {
    const LispLspVocab view = lisp_lsp_vocab(Kind);
    static const std::vector<LispLspVocabEntry> entries(view.entries, view.entries + view.count);
    return entries;
}
}  // namespace lisp_vocab_shim

inline const std::vector<LispLspVocabEntry> &LispLspSpecialFormVocab() {
    return lisp_vocab_shim::table<LISP_LSP_VOCAB_SPECIAL_FORMS>();
}
inline const std::vector<LispLspVocabEntry> &LispLspMacroVocab() {
    return lisp_vocab_shim::table<LISP_LSP_VOCAB_MACROS>();
}
inline const std::vector<LispLspVocabEntry> &LispLspFunctionVocab() {
    return lisp_vocab_shim::table<LISP_LSP_VOCAB_FUNCTIONS>();
}
inline const std::vector<LispLspVocabEntry> &LispLspLambdaKeywordVocab() {
    return lisp_vocab_shim::table<LISP_LSP_VOCAB_LAMBDA_KEYWORDS>();
}
inline const std::vector<LispLspVocabEntry> &LispLspDeclarationVocab() {
    return lisp_vocab_shim::table<LISP_LSP_VOCAB_DECLARATIONS>();
}
inline const std::vector<LispLspVocabEntry> &LispLspLoopKeywordVocab() {
    return lisp_vocab_shim::table<LISP_LSP_VOCAB_LOOP_KEYWORDS>();
}

inline const LispLspVocabEntry *LispLspFindVocab(const std::string &upper_name) {
    return lisp_lsp_find_vocab(mepc::sv(upper_name));
}
inline const LispLspVocabEntry *LispLspFindLoopKeyword(const std::string &upper_name) {
    return lisp_lsp_find_loop_keyword(mepc::sv(upper_name));
}
#endif

#endif
