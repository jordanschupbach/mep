#ifndef MEP_HASKELL_LSP_STDLIB_H
#define MEP_HASKELL_LSP_STDLIB_H

// The library names mep-haskell-lsp knows without indexing anything: the
// exports of Prelude and the common boot-library modules (Data.List,
// Data.Map.Strict, Control.Monad, System.IO, ...), generated from ghci by
// tools/gen_haskell_vocab.py into haskell_lsp_stdlib.c.

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HaskellStdEntry {
    const char *module;     // Prelude, Data.Map.Strict, ...
    const char *kind;       // function method class data type constructor
    const char *name;       // map, Map, Just, <$> (operators without parentheses)
    const char *signature;  // `map :: (a -> b) -> [a] -> [b]`, `data Maybe a = Nothing | Just a`
    const char *container;  // the class of a method, the type of a constructor, else ""
    const char *doc;        // Haddock markup, the first paragraphs
} HaskellStdEntry;

extern const HaskellStdEntry kHaskellStd[];
extern const size_t kHaskellStdCount;

#ifdef __cplusplus
}
#endif

#endif  // MEP_HASKELL_LSP_STDLIB_H
