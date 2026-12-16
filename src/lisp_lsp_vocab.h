#ifndef MEP_LISP_LSP_VOCAB_H
#define MEP_LISP_LSP_VOCAB_H

#include "base/str.h"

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

#endif
