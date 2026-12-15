#ifndef MEP_SCHEME_LSP_NAMES_H
#define MEP_SCHEME_LSP_NAMES_H

// mep-scheme-lsp's vocabulary: every name the modules Guile ships export
// -- (guile), R7RS-small's (scheme ...) libraries, the SRFIs, the common
// (ice-9 ...) and (rnrs ...) modules -- with its kind, the argument counts
// Guile's own arity allows, and its argument list. Generated from a
// running Guile by tools/gen_scheme_vocab.scm into scheme_lsp_names.c;
// sorted by name, then module.

#ifdef __cplusplus
extern "C" {
#endif

typedef enum SchemeVocabKind {
    SCHEME_VOCAB_SYNTAX,
    SCHEME_VOCAB_PROCEDURE,
    SCHEME_VOCAB_VARIABLE
} SchemeVocabKind;

typedef struct SchemeVocabEntry {
    const char *name;
    const char *module;  // "guile", "scheme base", "srfi srfi-1", ...
    SchemeVocabKind kind;
    int min_args;  // -2: unknown (keyword arguments, or not a procedure)
    int max_args;  // -1: any number more; -2: unknown
    const char *signature;  // "(list-tail list k)", "" when none
} SchemeVocabEntry;

/** @brief The first entry of the generated table. */
const SchemeVocabEntry *SchemeVocabBegin(void);
/** @brief One past the last entry of the generated table. */
const SchemeVocabEntry *SchemeVocabEnd(void);

#ifdef __cplusplus
}
#endif

#endif  // MEP_SCHEME_LSP_NAMES_H
