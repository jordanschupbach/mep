#ifndef MEP_PROLOG_LSP_BUILTINS_H
#define MEP_PROLOG_LSP_BUILTINS_H

// The predicates mep-prolog-lsp knows without indexing anything: SWI-Prolog's
// built-ins (module system), the library predicates it autoloads (lists,
// apply, aggregate, strings, ...) and the exports of the libraries programs
// commonly load (clpfd, dcg/basics, ...), generated from swipl and its manual
// by tools/gen_prolog_vocab.py into prolog_lsp_builtins.c.

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PrologBuiltin {
    const char *module;   // system, lists, apply, clpfd, dcg_basics, ...
    const char *name;     // append, format, #=, ...
    int arity;            // as written: a DCG nonterminal's (`digits//1` is 1)
    bool dcg;             // a grammar rule (name//arity)
    const char *head;     // the manual's or PlDoc's mode line: `append(?List1, ?List2, ?List1AndList2)`
    const char *summary;  // the manual index's one-line summary
} PrologBuiltin;

extern const PrologBuiltin kPrologBuiltins[];
extern const size_t kPrologBuiltinCount;

#ifdef __cplusplus
}
#endif

#endif  // MEP_PROLOG_LSP_BUILTINS_H
